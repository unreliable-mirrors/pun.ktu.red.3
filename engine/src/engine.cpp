#include <pun/engine/engine.hpp>

#include <algorithm>
#include <cassert>
#include <cmath>
#include <mutex>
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
      track_count_(config.tracks),
      listen_seconds_(config.listen_seconds > 0.0 ? config.listen_seconds : 30.0),
      listen_exchange_(config.snapshot_retire_capacity),
      tracks_(config.tracks),
      take_margin_seconds_(config.take_copy_margin_seconds >= 0.0 ? config.take_copy_margin_seconds : 0.0),
      take_silence_(config.take_silence_threshold),
      take_copier_background_(config.take_copier_background),
      take_arms_(config.tracks),
      take_marks_(std::max<std::size_t>(config.take_mark_capacity, 1)),
      pending_takes_(),
      last_takes_(config.tracks),
      cache_(config.pitch_cache),
      pool_(config.voices, config.steal_fade_slots, config.live_shifters, config.pitch_shifter),
      // One per voice slot (each slot pins at most one snapshot) plus room
      // for a couple that wait on a full retire queue.
      held_capacity_(pool_.voice_count() + pool_.fade_slot_count() + 2),
      key_events_(64)
{
    voice_position_hz_ = config.voice_position_hz;
    held_ = std::make_unique<const ProjectSnapshot*[]>(held_capacity_);
    held_sets_ = std::make_unique<const PitchSet*[]>(held_capacity_);
    analyzer_ = std::make_unique<KeyAnalyzer>(
        [this](const KeyAnalyzer::Job& job, const PitchDetection& result) { key_analysed(job, result); },
        config.key_analyzer);
    housekeeping_ = std::make_unique<HousekeepingThread>(
        [this] {
            exchange_.collect();
            listen_exchange_.collect(); // replaced ListenSets, and buffers no one holds
            cache_.collect();
            (void)apply_pending_root(); // a note taken by SET ROOT
            if (take_copier_background_) {
                (void)copy_takes(); // marked takes whose range is written
            }
        },
                                                         config.housekeeping_period);
    shaper_ = std::make_unique<SoundShaper>(
        pool_.sinc_table(),
        [this](const SoundShaper::Job& job, std::shared_ptr<const Sample> rendered) {
            shape_rendered(job, std::move(rendered));
        },
        config.sound_shaper);
}

Engine::~Engine()
{
    closing_.store(true); // no more roots applied from the analyser or housekeeping
    shaper_.reset(); // no more publishes from its thread
    analyzer_.reset();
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
    tempo_bpm_.store(clock_->state().tempo_bpm, std::memory_order_relaxed);
    beats_per_bar_.store(clock_->state().beats_per_bar, std::memory_order_relaxed);
    grid_beat_position_.store(clock_->grid().beat_position, std::memory_order_relaxed);
    posted_voice_count_ = 0;
    voice_position_interval_ =
        voice_position_hz_ > 0.0 ? std::max<std::int64_t>(1, std::llround(sample_rate / voice_position_hz_)) : 0;
    next_voice_positions_ = 0;
    posted_positions_ = 0;
    keys_not_cached_ = 0;
    take_arms_.assign(take_arms_.size(), TakeArm{});
    armed_count_ = 0;
    bar_line_count_ = 0;
    take_limit_frames_ = static_cast<std::int64_t>(std::max(1.0, std::round(listen_seconds_ * sample_rate)));
    swallowed_.fill(false);
    schedule_count_ = 0;
    sample_time_ = 0;
    sample_rate_ = sample_rate;
    max_block_size_ = max_block_size;
    {
        // New buffers for every live track, at this rate: listening starts
        // over with engine sample time.
        std::lock_guard lock(tracks_mutex_);
        listen_rate_ = sample_rate;
        listen_block_ = max_block_size;
        for (TrackListen& t : tracks_) {
            t.buffer = make_listen_buffer_locked(t.source);
        }
        publish_tracks_locked();
    }
    prepared_ = true;
}

std::shared_ptr<ListenBuffer> Engine::make_listen_buffer_locked(const TrackSource& source) const
{
    if (!source.live() || !(listen_rate_ > 0.0)) {
        return nullptr;
    }
    const auto frames = static_cast<std::size_t>(std::max(1.0, std::round((listen_seconds_ + take_margin_seconds_) * listen_rate_)));
    return std::make_shared<ListenBuffer>(source.channels, frames, listen_block_, listen_rate_);
}

void Engine::publish_tracks_locked()
{
    auto set = std::make_unique<ListenSet>();
    set->tracks = tracks_;
    listen_exchange_.publish(std::move(set));
}

bool Engine::set_track_source(std::size_t track, TrackSource source)
{
    if (track >= track_count_ || !source.valid()) {
        return false;
    }
    if (!source.live()) {
        source = TrackSource::none();
    }
    std::shared_ptr<ListenBuffer> replaced; // released after the lock
    std::lock_guard lock(tracks_mutex_);
    TrackListen& t = tracks_[track];
    if (t.source == source) {
        return true;
    }
    t.source = source;
    replaced = std::exchange(t.buffer, make_listen_buffer_locked(source));
    publish_tracks_locked();
    return true;
}

bool Engine::set_track_monitor(std::size_t track, bool on)
{
    if (track >= track_count_) {
        return false;
    }
    std::lock_guard lock(tracks_mutex_);
    if (tracks_[track].monitor != on) {
        tracks_[track].monitor = on;
        publish_tracks_locked();
    }
    return true;
}

Engine::TrackStatus Engine::track_status(std::size_t track) const
{
    TrackStatus s;
    if (track >= track_count_) {
        return s;
    }
    std::lock_guard lock(tracks_mutex_);
    const TrackListen& t = tracks_[track];
    s.source = t.source;
    s.monitor = t.monitor;
    s.buffer = t.buffer;
    return s;
}

std::size_t Engine::listen_frames() const
{
    std::lock_guard lock(tracks_mutex_);
    return listen_rate_ > 0.0 ? static_cast<std::size_t>(std::max(1.0, std::round(listen_seconds_ * listen_rate_)))
                              : 0;
}

void Engine::publish(std::unique_ptr<const ProjectSnapshot> snapshot)
{
    if (!snapshot) {
        return;
    }
    std::unique_ptr<const ProjectSnapshot> replaced; // freed after the lock
    std::lock_guard lock(shape_mutex_);
    given_ = *snapshot;
    const std::shared_ptr<const Sample>& source = snapshot->zone.source;
    const bool new_source = base_ == nullptr || base_->zone.source != source;
    if (new_source) {
        reset_key_locked(); // a new sound: its root starts over (a root by hand too)
    }
    if (take_source_ != nullptr && source != take_source_) {
        take_source_ = nullptr; // another sound: the kept take's root no longer follows the zone's
        take_source_id_ = 0;
    }
    if (new_source && source != nullptr && source == reloaded_.source) {
        take_up_reloaded_locked(); // a take read back from disk (issue #25)
    }
    if (source == nullptr) {
        replaced = std::move(base_);
        shaper_->cancel();
        rendered_source_ = nullptr;
        rendered_ = nullptr;
        playing_source_ = nullptr;
        playing_shape_ = ShapeReadout{};
        playing_ = snapshot->zone.sample;
        publish_locked(std::move(snapshot));
        return;
    }

    requested_ = read_shape(*source, snapshot->zone.shape);
    replaced = std::exchange(base_, std::move(snapshot));
    if (requested_.as_is) {
        shaper_->cancel();
        publish_shaped_locked(source, requested_);
        return;
    }
    if (rendered_ != nullptr && rendered_source_ == source && rendered_shape_.same_render(requested_)) {
        shaper_->cancel();
        publish_shaped_locked(rendered_, rendered_shape_);
        return;
    }
    shaper_->request(SoundShaper::Job{source, requested_});
    if (playing_ != nullptr && playing_source_ == source) {
        publish_shaped_locked(playing_, playing_shape_); // the snapshot's other changes, now
    }
    // else: a new source; published when its render lands (shape_rendered).
}

void Engine::publish_locked(std::unique_ptr<const ProjectSnapshot> snapshot)
{
    const SamplerZone& zone = snapshot->zone;
    cache_.set_sound(zone.sample, zone.root_key, zone.fine_tune_cents);
    exchange_.publish(std::move(snapshot));
}

void Engine::publish_shaped_locked(std::shared_ptr<const Sample> sound, const ShapeReadout& shape)
{
    auto snapshot = std::make_unique<ProjectSnapshot>(*base_);
    snapshot->zone.sample = sound;
    snapshot->zone.shape_readout = shape;
    playing_source_ = base_->zone.source;
    playing_shape_ = shape;
    playing_ = std::move(sound);
    const Root root = root_locked();
    snapshot->zone.root_key = root.note;
    snapshot->zone.fine_tune_cents = root.cents == 0.0 ? 0.0 : -root.cents;
    published_note_ = snapshot->zone.root_key;
    published_fine_ = snapshot->zone.fine_tune_cents;
    if (playing_ != analysed_) {
        analysed_ = playing_; // a new sound: find its key (the root above stays until then)
        analyzing_ = true;
        analyzer_->request(KeyAnalyzer::Job{playing_, playing_source_, shape.semitones});
    }
    publish_locked(std::move(snapshot));
    post_key_locked();
}

Engine::Root Engine::root_locked() const noexcept
{
    if (by_hand_) {
        // Varispeed moves the pitch by exactly its semitones.
        const double pitch = hand_pitch_ + (playing_shape_.semitones - hand_semitones_);
        const double note = std::clamp(std::round(pitch), 0.0, 127.0);
        return {static_cast<std::uint8_t>(note), (pitch - note) * 100.0, RootOrigin::by_hand};
    }
    if (detected_) {
        if (detection_.known) {
            // Whole cents: a perfectly tuned sound keeps its root playing as is.
            return {detection_.note, std::round(detection_.cents), RootOrigin::detected};
        }
        return {60, 0.0, RootOrigin::unknown}; // plays at its own pitch on C3
    }
    if (base_ != nullptr) {
        return {static_cast<std::uint8_t>(base_->zone.root_key & 127), -base_->zone.fine_tune_cents,
                RootOrigin::given};
    }
    return {60, 0.0, RootOrigin::given};
}

void Engine::reset_key_locked()
{
    analyzer_->cancel();
    analysed_ = nullptr;
    analyzing_ = false;
    detected_ = false;
    detection_ = PitchDetection{};
    by_hand_ = false;
    key_posted_ = false;
}

void Engine::republish_root_locked()
{
    if (base_ == nullptr || playing_ == nullptr || playing_source_ != base_->zone.source) {
        return;
    }
    const Root root = root_locked();
    const double fine = root.cents == 0.0 ? 0.0 : -root.cents;
    if (root.note == published_note_ && fine == published_fine_) {
        post_key_locked(); // the origin may have changed
        return;
    }
    publish_shaped_locked(playing_, playing_shape_);
}

bool Engine::set_root_locked(double pitch)
{
    if (base_ == nullptr || playing_ == nullptr || !std::isfinite(pitch)) {
        return false;
    }
    by_hand_ = true;
    hand_pitch_ = std::clamp(pitch, 0.0, 127.0);
    hand_semitones_ = playing_shape_.semitones;
    republish_root_locked();
    return true;
}

void Engine::post_key_locked() noexcept
{
    if (base_ == nullptr) {
        return;
    }
    const Root root = root_locked();
    post_take_root_locked(root);
    KeyEvent k{};
    k.root_note = root.note;
    k.origin = root.origin;
    k.analyzing = analyzing_;
    k.detected = detected_ && detection_.known;
    k.root_cents = static_cast<float>(root.cents);
    k.confidence = detected_ ? static_cast<float>(detection_.confidence) : 0.0f;
    if (key_posted_ && k.root_note == posted_key_.root_note && k.origin == posted_key_.origin &&
        k.analyzing == posted_key_.analyzing && k.detected == posted_key_.detected &&
        k.root_cents == posted_key_.root_cents && k.confidence == posted_key_.confidence) {
        return;
    }
    posted_key_ = k;
    key_posted_ = true;
    if (!key_events_.try_push(Event::make_key(k))) {
        dropped_events_.fetch_add(1, std::memory_order_relaxed);
    }
}

void Engine::key_analysed(const KeyAnalyzer::Job& job, const PitchDetection& result)
{
    std::lock_guard lock(shape_mutex_);
    if (closing_.load() || base_ == nullptr || base_->zone.source != job.source) {
        return; // the zone plays another sound now
    }
    // A result for an older render of the same source is still applied
    // (closer than what plays); the newer one follows.
    detected_ = true;
    detection_ = result;
    analyzing_ = job.sound != analysed_;
    if (by_hand_) {
        post_key_locked(); // the root by hand stays
        return;
    }
    republish_root_locked();
}

Engine::KeyStatus Engine::key_status() const
{
    KeyStatus s;
    s.analyses = analyzer_->stats();
    s.set_root_armed = set_root_armed_.load(std::memory_order_acquire);
    std::lock_guard lock(shape_mutex_);
    if (base_ == nullptr) {
        return s;
    }
    const Root root = root_locked();
    s.keyed = true;
    s.analyzing = analyzing_;
    s.origin = root.origin;
    s.root_note = root.note;
    s.root_cents = root.cents;
    s.detected = detected_;
    s.detection = detection_;
    return s;
}

bool Engine::set_root(std::uint8_t note, double cents)
{
    std::lock_guard lock(shape_mutex_);
    return set_root_locked(static_cast<double>(note & 127) + cents / 100.0);
}

bool Engine::nudge_root(int semitones)
{
    std::lock_guard lock(shape_mutex_);
    const Root root = root_locked();
    return set_root_locked(static_cast<double>(root.note + semitones) + root.cents / 100.0);
}

bool Engine::set_root_cents(double cents)
{
    std::lock_guard lock(shape_mutex_);
    const Root root = root_locked();
    return set_root_locked(static_cast<double>(root.note) + cents / 100.0);
}

bool Engine::clear_root()
{
    std::lock_guard lock(shape_mutex_);
    if (!by_hand_) {
        return false;
    }
    by_hand_ = false;
    republish_root_locked();
    return true;
}

bool Engine::apply_pending_root()
{
    if (closing_.load()) {
        return false;
    }
    const int note = pending_root_note_.exchange(-1, std::memory_order_acquire);
    if (note < 0) {
        return false;
    }
    std::lock_guard lock(shape_mutex_);
    const Root root = root_locked();
    return set_root_locked(static_cast<double>(note) + root.cents / 100.0);
}

void Engine::shape_rendered(const SoundShaper::Job& job, std::shared_ptr<const Sample> rendered)
{
    std::lock_guard lock(shape_mutex_);
    if (base_ == nullptr || base_->zone.source != job.source) {
        return; // the zone plays something else now: dropped (freed here)
    }
    rendered_source_ = job.source;
    rendered_shape_ = job.shape;
    rendered_ = std::move(rendered);
    if (playing_ != nullptr && playing_source_ == job.source && playing_shape_.same_render(requested_)) {
        return; // what plays already is what was asked for (e.g. back to an earlier setting)
    }
    publish_shaped_locked(rendered_, rendered_shape_);
}

Engine::ShapeStatus Engine::shape_status() const
{
    ShapeStatus s;
    s.renders = shaper_->stats();
    std::lock_guard lock(shape_mutex_);
    s.shaping = base_ != nullptr;
    s.requested = requested_;
    s.playing = playing_shape_;
    s.up_to_date = s.shaping && playing_ != nullptr && playing_source_ == base_->zone.source &&
                   playing_shape_.same_render(requested_);
    return s;
}

std::shared_ptr<const Sample> Engine::playing_sound() const
{
    std::lock_guard lock(shape_mutex_);
    return playing_;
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
    if (snapshot != nullptr) {
        pool_.set_direction(snapshot->zone.direction); // a change turns sounding notes around (issue #16)
        pool_.set_loop(snapshot->zone);                // a moved loop moves under sounding notes (issue #22)
    }

    clock_->begin_block(frames);
    drain_commands();

    const TransportState at_start = clock_->state();
    tempo_bpm_.store(at_start.tempo_bpm, std::memory_order_relaxed);
    beats_per_bar_.store(at_start.beats_per_bar, std::memory_order_relaxed);
    grid_beat_position_.store(clock_->grid().beat_position, std::memory_order_relaxed);
    post(Event::make_playhead(at_start.sample_position, at_start.beat_position, sample_time_));
    post_input_levels(inputs, in_channels, out_offset, frames);
    post_voice_positions();
    const ListenSet* listen_set = listen_exchange_.acquire();
    listen_now_ = listen_set;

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
        advance_clock(pos, end);
        pos = end;
    }

    retire_unused_snapshots();

    // left / right become the master (monitoring, gain); the tracks listen.
    listen(listen_set, inputs, in_channels, out_offset, left, right, gain, frames);

    for (std::uint32_t c = 0; c < channels; ++c) {
        float* out = outputs[c];
        if (out == nullptr) {
            continue;
        }
        out += out_offset;
        if (channels == 1) {
            for (std::uint32_t i = 0; i < frames; ++i) {
                out[i] = (left[i] + right[i]) * 0.5f;
            }
        } else if (c < 2) {
            std::copy_n(c == 0 ? left : right, frames, out);
        } else {
            std::fill_n(out, frames, 0.0f);
        }
    }
    sample_time_ += frames;
}

namespace {

float peak_of(const float* data, std::uint32_t frames) noexcept
{
    float peak = 0.0f;
    if (data != nullptr) {
        for (std::uint32_t i = 0; i < frames; ++i) {
            const float a = data[i] < 0.0f ? -data[i] : data[i];
            peak = a > peak ? a : peak;
        }
    }
    return peak;
}

} // namespace

void Engine::listen(const ListenSet* set, const float* const* inputs, std::uint32_t in_channels,
                    std::uint32_t in_offset, float* left, float* right, float gain, std::uint32_t frames) noexcept
{
    const auto input = [&](std::uint32_t c) -> const float* {
        return c < in_channels && inputs[c] != nullptr ? inputs[c] + in_offset : nullptr;
    };
    const std::size_t count = set != nullptr ? set->tracks.size() : 0;

    // Monitoring: input tracks only (a master track would feed back).
    for (std::size_t t = 0; t < count; ++t) {
        const TrackListen& track = set->tracks[t];
        if (!track.monitor || track.source.kind != SourceKind::input) {
            continue;
        }
        const float* l = input(track.source.first_channel);
        const float* r = track.source.channels == 2 ? input(track.source.first_channel + 1) : l;
        if (l != nullptr) {
            for (std::uint32_t i = 0; i < frames; ++i) {
                left[i] += l[i];
            }
        }
        if (r != nullptr) {
            for (std::uint32_t i = 0; i < frames; ++i) {
                right[i] += r[i];
            }
        }
    }

    if (gain != 1.0f) {
        for (std::uint32_t i = 0; i < frames; ++i) {
            left[i] *= gain;
            right[i] *= gain;
        }
    }

    // Listening: every live track writes its source's block.
    for (std::size_t t = 0; t < count; ++t) {
        const TrackListen& track = set->tracks[t];
        ListenBuffer* buffer = track.buffer.get();
        if (buffer == nullptr) {
            continue;
        }
        const float* data[2] = {nullptr, nullptr};
        if (track.source.kind == SourceKind::master) {
            data[0] = left;
            data[1] = right;
        } else {
            data[0] = input(track.source.first_channel);
            data[1] = track.source.channels == 2 ? input(track.source.first_channel + 1) : nullptr;
        }
        buffer->write(data, frames, sample_time_);
        const float peak_l = peak_of(data[0], frames);
        const float peak_r = buffer->channels() == 2 ? peak_of(data[1], frames) : peak_l;
        post(Event::make_track_level(static_cast<std::uint32_t>(t), peak_l, peak_r, sample_time_));
    }
}

void Engine::post_voice_count(std::int64_t now) noexcept
{
    const std::uint32_t active = pool_.active_voices();
    if (active != posted_voice_count_) {
        posted_voice_count_ = active;
        post(Event::make_voice_count(active, now));
    }
}
void Engine::post_voice_positions() noexcept
{
    if (voice_position_interval_ == 0 || sample_time_ < next_voice_positions_) {
        return;
    }
    // The next round on the rate's grid after this block's start.
    next_voice_positions_ = (sample_time_ / voice_position_interval_ + 1) * voice_position_interval_;
    std::uint32_t count = 0;
    for (std::size_t s = 0; s < pool_.voice_count(); ++s) {
        count += pool_.info(s).stage != AmpEnvelope::Stage::idle ? 1u : 0u;
    }
    count = std::min<std::uint32_t>(count, VoicePositionEvent::max_count);
    if (count == 0) {
        if (posted_positions_ != 0) {
            post(Event::make_voice_position(VoicePositionEvent{0.0, 0, 0, 0, VoicePositionEvent::no_tape, 0, false},
                                            sample_time_));
        }
        posted_positions_ = 0;
        return;
    }
    std::uint32_t index = 0;
    for (std::size_t s = 0; s < pool_.voice_count() && index < count; ++s) {
        const VoiceInfo v = pool_.info(s);
        if (v.stage == AmpEnvelope::Stage::idle) {
            continue;
        }
        // Tape left (issue #23), in milliseconds of real time.
        std::uint16_t tape = VoicePositionEvent::no_tape;
        if (v.tape_left >= 0) {
            const double ms = std::round(static_cast<double>(v.tape_left) * 1000.0 / sample_rate_);
            tape = static_cast<std::uint16_t>(std::min(ms, static_cast<double>(VoicePositionEvent::no_tape - 1)));
        }
        post(Event::make_voice_position(VoicePositionEvent{v.position, static_cast<std::uint16_t>(s),
                                                           static_cast<std::uint8_t>(index++),
                                                           static_cast<std::uint8_t>(count), tape, v.note,
                                                           v.rate < 0.0},
                                        sample_time_));
    }
    posted_positions_ = count;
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
        if (set_root_armed_.load(std::memory_order_relaxed) &&
            set_root_armed_.exchange(false, std::memory_order_acq_rel)) {
            // SET ROOT: this note becomes the root (applied off this thread)
            // and is not sounded; nor is its note off.
            const auto note = static_cast<std::uint8_t>(command.payload.note_on.note & 127);
            swallowed_[note] = true;
            pending_root_note_.store(note, std::memory_order_release);
            post(Event::make_root_set(note, now));
            break;
        }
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
    case CommandType::note_off: {
        const auto note = static_cast<std::uint8_t>(command.payload.note_off.note & 127);
        if (swallowed_[note]) {
            swallowed_[note] = false; // the SET ROOT note's own note off
            break;
        }
        pool_.note_off(command.payload.note_off.note, now);
        break;
    }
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
    case CommandType::stop_take:
        stop_pressed(command.payload.stop_take.track, now);
        break;
    }
}

void Engine::post_transport(std::int64_t now) noexcept
{
    const TransportState s = clock_->state();
    post(Event::make_transport(s.tempo_bpm, s.beats_per_bar, s.playing, now));
}

void Engine::advance_clock(std::uint32_t pos, std::uint32_t end) noexcept
{
    // Each pass advances at least one frame, so a clock whose grid misbehaves
    // cannot hold the loop.
    while (pos < end) {
        const GridState g = clock_->grid();
        const std::int64_t to_beat = g.frames_to_next_beat;
        if (to_beat < 0 || to_beat >= static_cast<std::int64_t>(end - pos)) {
            break;
        }
        const auto at = pos + static_cast<std::uint32_t>(to_beat);
        post(Event::make_beat(static_cast<std::uint32_t>(g.next_bar()), g.next_beat_in_bar(), g.beats_per_bar,
                              static_cast<float>(g.next_tempo_bpm), sample_time_ + at));
        if (g.next_beat_in_bar() == 0) {
            bar_lines_[bar_line_count_ % bar_history] = sample_time_ + at;
            ++bar_line_count_;
        }
        if (armed_count_ > 0) {
            take_beat(g, sample_time_ + at); // the countdown, and the keep at the bar line
        }
        clock_->advance(at + 1 - pos); // past the boundary's frame
        pos = at + 1;
    }
    if (pos < end) {
        clock_->advance(end - pos);
    }
}

void Engine::post(const Event& event) noexcept
{
    if (!events_.try_push(event)) {
        dropped_events_.fetch_add(1, std::memory_order_relaxed);
    }
}

} // namespace pun::engine
