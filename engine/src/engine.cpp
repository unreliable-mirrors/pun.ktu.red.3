#include <pun/engine/engine.hpp>

#include <algorithm>
#include <cassert>
#include <stdexcept>

namespace pun::engine {

Engine::Engine(const EngineConfig& config)
    : guard_(config.violation_handler, config.violation_context),
      clock_(config.clock != nullptr ? config.clock : &internal_clock_),
      commands_(config.command_capacity),
      events_(config.event_capacity),
      schedule_(std::make_unique<Scheduled[]>(std::max<std::size_t>(config.schedule_capacity, 1))),
      schedule_capacity_(std::max<std::size_t>(config.schedule_capacity, 1)),
      exchange_(config.snapshot_retire_capacity)
{
    housekeeping_ = std::make_unique<HousekeepingThread>([this] { exchange_.collect(); },
                                                         config.housekeeping_period);
}

Engine::~Engine()
{
    housekeeping_.reset(); // stop and run the last collect() before exchange_ goes
}

void Engine::prepare(double sample_rate, std::uint32_t max_block_size)
{
    if (!(sample_rate > 0.0) || max_block_size == 0) {
        throw std::invalid_argument("Engine::prepare: sample rate and maximum block size must be positive");
    }
    scratch_.assign(max_block_size, 0.0f);
    clock_->prepare(sample_rate);
    if (clock_ != &internal_clock_) {
        internal_clock_.prepare(sample_rate);
    }
    tone_.prepare(sample_rate);
    schedule_count_ = 0;
    sample_time_ = 0;
    sample_rate_ = sample_rate;
    max_block_size_ = max_block_size;
    prepared_ = true;
}

void Engine::render(float* const* outputs, std::uint32_t channels, std::uint32_t frames) noexcept
{
    AudioThreadScope scope(guard_);

    if (!prepared_) {
        for (std::uint32_t c = 0; c < channels; ++c) {
            if (outputs[c] != nullptr) {
                std::fill_n(outputs[c], frames, 0.0f);
            }
        }
        return;
    }

    assert(frames <= max_block_size_ && "Engine::render: more frames than prepare()'s max_block_size");
    std::uint32_t done = 0;
    while (done < frames) {
        const std::uint32_t n = std::min(max_block_size_, frames - done);
        render_block(outputs, channels, done, n);
        done += n;
    }
}

void Engine::render_block(float* const* outputs, std::uint32_t channels, std::uint32_t out_offset,
                          std::uint32_t frames) noexcept
{
    const ProjectSnapshot* snapshot = exchange_.acquire();
    const float gain = snapshot != nullptr ? snapshot->master_gain : 1.0f;

    clock_->begin_block(frames);
    drain_commands();

    const TransportState at_start = clock_->state();
    post(Event::make_playhead(at_start.sample_position, at_start.beat_position, sample_time_));

    std::uint32_t pos = 0;
    while (pos < frames) {
        const std::int64_t now = sample_time_ + pos;
        while (schedule_count_ > 0 && schedule_[schedule_count_ - 1].due <= now) {
            --schedule_count_;
            apply(schedule_[schedule_count_].command, now);
        }
        std::uint32_t end = frames;
        if (schedule_count_ > 0) {
            const std::int64_t next = schedule_[schedule_count_ - 1].due - sample_time_;
            if (next < static_cast<std::int64_t>(frames)) {
                end = static_cast<std::uint32_t>(next);
            }
        }
        tone_.render(scratch_.data() + pos, end - pos);
        clock_->advance(end - pos);
        pos = end;
    }

    for (std::uint32_t c = 0; c < channels; ++c) {
        float* out = outputs[c];
        if (out == nullptr) {
            continue;
        }
        out += out_offset;
        for (std::uint32_t i = 0; i < frames; ++i) {
            out[i] = scratch_[i] * gain;
        }
    }
    sample_time_ += frames;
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

void Engine::apply(const Command& command, std::int64_t now) noexcept
{
    switch (command.type) {
    case CommandType::note_on:
        tone_.note_on(command.payload.note_on.note, command.payload.note_on.velocity);
        break;
    case CommandType::note_off:
        tone_.note_off(command.payload.note_off.note);
        break;
    case CommandType::set_parameter:
        break; // no processor parameters yet (issue #4 onwards)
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
