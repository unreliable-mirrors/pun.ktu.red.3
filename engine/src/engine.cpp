#include <pun/engine/engine.hpp>

#include <algorithm>
#include <cassert>
#include <stdexcept>
#include <utility>

namespace pun::engine {

Engine::Engine(const EngineConfig& config)
    : guard_(config.violation_handler, config.violation_context),
      clock_(config.clock != nullptr ? config.clock : &internal_clock_),
      commands_(config.command_capacity),
      events_(config.event_capacity),
      schedule_(std::make_unique<Scheduled[]>(std::max<std::size_t>(config.schedule_capacity, 1))),
      schedule_capacity_(std::max<std::size_t>(config.schedule_capacity, 1)),
      exchange_(config.snapshot_retire_capacity),
      cache_(config.pitch_cache),
      pool_(config.voices, config.steal_fade_slots, config.live_shifters, config.pitch_shifter),
      // One per voice slot (each slot pins at most one snapshot) plus room
      // for a couple that wait on a full retire queue.
      held_capacity_(pool_.voice_count() + pool_.fade_slot_count() + 2)
{
    held_ = std::make_unique<const ProjectSnapshot*[]>(held_capacity_);
    held_sets_ = std::make_unique<const PitchSet*[]>(held_capacity_);
    housekeeping_ = std::make_unique<HousekeepingThread>(
        [this] {
            exchange_.collect();
            cache_.collect();
        },
                                                         config.housekeeping_period);
}

Engine::~Engine()
{
    housekeeping_.reset(); // stop and run the last collect() before exchange_ goes
    for (std::size_t i = 0; i < held_count_; ++i) {
        delete held_[i];
    }
    for (std::size_t i = 0; i < held_sets_count_; ++i) {
        delete held_sets_[i];
    }
}

void Engine::prepare(double sample_rate, std::uint32_t max_block_size)
{
    if (!(sample_rate > 0.0) || max_block_size == 0) {
        throw std::invalid_argument("Engine::prepare: sample rate and maximum block size must be positive");
    }
    mix_left_.assign(max_block_size, 0.0f);
    mix_right_.assign(max_block_size, 0.0f);
    clock_->prepare(sample_rate);
    if (clock_ != &internal_clock_) {
        internal_clock_.prepare(sample_rate);
    }
    pool_.prepare(sample_rate); // held snapshots are no longer used: retired at the next block
    posted_voice_count_ = 0;
    keys_not_cached_ = 0;
    schedule_count_ = 0;
    sample_time_ = 0;
    sample_rate_ = sample_rate;
    max_block_size_ = max_block_size;
    prepared_ = true;
}

void Engine::publish(std::unique_ptr<const ProjectSnapshot> snapshot)
{
    if (!snapshot) {
        return;
    }
    const SamplerZone& zone = snapshot->zone;
    cache_.set_sound(zone.sample, zone.root_key, zone.fine_tune_cents);
    exchange_.publish(std::move(snapshot));
}

void Engine::render(float* const* outputs, std::uint32_t channels, std::uint32_t frames) noexcept
{
    render(nullptr, 0, outputs, channels, frames);
}

void Engine::render(const float* const* inputs, std::uint32_t in_channels, float* const* outputs,
                    std::uint32_t out_channels, std::uint32_t frames) noexcept
{
    AudioThreadScope scope(guard_);

    if (!prepared_) {
        for (std::uint32_t c = 0; c < out_channels; ++c) {
            if (outputs[c] != nullptr) {
                std::fill_n(outputs[c], frames, 0.0f);
            }
        }
        return;
    }

    if (inputs == nullptr) {
        in_channels = 0;
    }
    assert(frames <= max_block_size_ && "Engine::render: more frames than prepare()'s max_block_size");
    std::uint32_t done = 0;
    while (done < frames) {
        const std::uint32_t n = std::min(max_block_size_, frames - done);
        render_block(inputs, in_channels, outputs, out_channels, done, n);
        done += n;
    }
}

void Engine::post_input_levels(const float* const* inputs, std::uint32_t in_channels, std::uint32_t offset,
                               std::uint32_t frames) noexcept
{
    for (std::uint32_t c = 0; c < in_channels; ++c) {
        const float* in = inputs[c];
        if (in == nullptr) {
            continue;
        }
        in += offset;
        float peak = 0.0f;
        for (std::uint32_t i = 0; i < frames; ++i) {
            const float a = in[i] < 0.0f ? -in[i] : in[i];
            peak = a > peak ? a : peak;
        }
        post(Event::make_input_level(c, peak, sample_time_));
    }
}

const PitchSet* Engine::acquire_pitch_set() noexcept
{
    SnapshotExchange<PitchSet>& sets = cache_.exchange();
    if (held_sets_count_ == held_capacity_) {
        return sets.current(); // no room to hold the one we'd replace: swap later
    }
    const PitchSet* replaced = nullptr;
    const PitchSet* set = sets.acquire_keeping_replaced(replaced);
    if (replaced != nullptr) {
        held_sets_[held_sets_count_++] = replaced;
    }
    return set;
}

const ProjectSnapshot* Engine::acquire_snapshot() noexcept
{
    if (held_count_ == held_capacity_) {
        return exchange_.current(); // no room to hold the one we'd replace: swap later
    }
    const ProjectSnapshot* replaced = nullptr;
    const ProjectSnapshot* snapshot = exchange_.acquire_keeping_replaced(replaced);
    if (replaced != nullptr) {
        held_[held_count_++] = replaced;
    }
    return snapshot;
}

void Engine::retire_unused_snapshots() noexcept
{
    std::size_t i = 0;
    while (i < held_count_) {
        if (!pool_.uses(held_[i]) && exchange_.retire(held_[i])) {
            held_[i] = held_[--held_count_];
        } else {
            ++i;
        }
    }
    i = 0;
    while (i < held_sets_count_) {
        if (!pool_.uses(held_sets_[i]) && cache_.exchange().retire(held_sets_[i])) {
            held_sets_[i] = held_sets_[--held_sets_count_];
        } else {
            ++i;
        }
    }
}

void Engine::render_block(const float* const* inputs, std::uint32_t in_channels, float* const* outputs,
                          std::uint32_t channels, std::uint32_t out_offset, std::uint32_t frames) noexcept
{
    const ProjectSnapshot* snapshot = acquire_snapshot();
    const PitchSet* pitches = acquire_pitch_set();
    const float gain = snapshot != nullptr ? snapshot->master_gain : 1.0f;

    clock_->begin_block(frames);
    drain_commands();

    const TransportState at_start = clock_->state();
    post(Event::make_playhead(at_start.sample_position, at_start.beat_position, sample_time_));
    post_input_levels(inputs, in_channels, out_offset, frames);

    float* left = mix_left_.data();
    float* right = mix_right_.data();
    std::fill_n(left, frames, 0.0f);
    std::fill_n(right, frames, 0.0f);

    std::uint32_t pos = 0;
    while (pos < frames) {
        const std::int64_t now = sample_time_ + pos;
        while (schedule_count_ > 0 && schedule_[schedule_count_ - 1].due <= now) {
            --schedule_count_;
            apply(schedule_[schedule_count_].command, snapshot, pitches, now);
        }
        post_voice_count(now);
        std::uint32_t end = frames;
        if (schedule_count_ > 0) {
            const std::int64_t next = schedule_[schedule_count_ - 1].due - sample_time_;
            if (next < static_cast<std::int64_t>(frames)) {
                end = static_cast<std::uint32_t>(next);
            }
        }
        pool_.render(left + pos, right + pos, end - pos, now);
        for (const std::int64_t t : pool_.finished()) {
            --posted_voice_count_;
            post(Event::make_voice_count(posted_voice_count_, t));
        }
        clock_->advance(end - pos);
        pos = end;
    }

    retire_unused_snapshots();

    for (std::uint32_t c = 0; c < channels; ++c) {
        float* out = outputs[c];
        if (out == nullptr) {
            continue;
        }
        out += out_offset;
        if (channels == 1) {
            for (std::uint32_t i = 0; i < frames; ++i) {
                out[i] = (left[i] + right[i]) * 0.5f * gain;
            }
        } else if (c < 2) {
            const float* mix = c == 0 ? left : right;
            for (std::uint32_t i = 0; i < frames; ++i) {
                out[i] = mix[i] * gain;
            }
        } else {
            std::fill_n(out, frames, 0.0f);
        }
    }
    sample_time_ += frames;
}

void Engine::post_voice_count(std::int64_t now) noexcept
{
    const std::uint32_t active = pool_.active_voices();
    if (active != posted_voice_count_) {
        posted_voice_count_ = active;
        post(Event::make_voice_count(active, now));
    }
}
void Engine::drain_commands() noexcept
{
    Command command{};
    while (true) {
        if (schedule_count_ == schedule_capacity_) {
            if (commands_.size_approx() > 0) {
                schedule_overflows_.fetch_add(1, std::memory_order_relaxed);
            }
            return;
        }
        if (!commands_.try_pop(command)) {
            return;
        }
        const std::int64_t due = sample_time_ + command.sample_offset;
        // Sorted latest-first; a new command goes after (closer to the front
        // than) every command due at or before it, so equal due times keep
        // queue order. Live commands (offset 0) land at the back in O(1).
        std::size_t i = schedule_count_;
        while (i > 0 && schedule_[i - 1].due <= due) {
            --i;
        }
        for (std::size_t j = schedule_count_; j > i; --j) {
            schedule_[j] = schedule_[j - 1];
        }
        schedule_[i] = Scheduled{due, command};
        ++schedule_count_;
    }
}

void Engine::apply(const Command& command, const ProjectSnapshot* snapshot, const PitchSet* pitches,
                   std::int64_t now) noexcept
{
    switch (command.type) {
    case CommandType::note_on:
        if (snapshot != nullptr) {
            const std::uint8_t note = command.payload.note_on.note;
            const KeySource source =
                pool_.note_on(snapshot->zone, snapshot, pitches, note, command.payload.note_on.velocity, now);
            if (source == KeySource::live || source == KeySource::stale || source == KeySource::not_cached) {
                cache_.note_played(note); // no current copy: render it next
            }
            if (source == KeySource::not_cached) {
                ++keys_not_cached_;
                post(Event::make_key_not_cached(note, now));
            }
        }
        break;
    case CommandType::note_off:
        pool_.note_off(command.payload.note_off.note);
        break;
    case CommandType::set_parameter:
        break; // no processor parameters yet
    case CommandType::transport: {
        const bool changed = command.payload.transport.action == TransportAction::start ? clock_->start()
                                                                                          : clock_->stop();
        if (changed) {
            post_transport(now);
        }
        break;
    }
    case CommandType::set_tempo:
        if (clock_->set_tempo(command.payload.set_tempo.bpm)) {
            post_transport(now);
        }
        break;
    }
}

void Engine::post_transport(std::int64_t now) noexcept
{
    const TransportState s = clock_->state();
    post(Event::make_transport(s.tempo_bpm, s.beats_per_bar, s.playing, now));
}

void Engine::post(const Event& event) noexcept
{
    if (!events_.try_push(event)) {
        dropped_events_.fetch_add(1, std::memory_order_relaxed);
    }
}

} // namespace pun::engine
