// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// STOP keeps the take (issue #14; see take.hpp and engine.hpp): the Engine's
// take members.
//
// Audio thread: arm, count down, mark the range (stop_pressed, take_beat,
// keep_take). No allocation, locks or waiting: the marks go out on a fixed
// SPSC queue, the states on the event queue.
//
// Copier (copy_takes): the housekeeping thread, or a caller between offline
// blocks. Copies a marked range out of the ring once it is written, and
// makes it the zone's sound.

#include <pun/engine/engine.hpp>
#include <pun/engine/sound_shape.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <mutex>
#include <utility>

namespace pun::engine {

namespace {

double frames_per_bar(const GridState& g, double rate) noexcept
{
    const double bpm = g.tempo_bpm > 0.0 ? g.tempo_bpm : 120.0;
    return 60.0 * rate * static_cast<double>(g.beats_per_bar == 0 ? 4u : g.beats_per_bar) / bpm;
}

} // namespace

std::int64_t Engine::bar_span(std::uint32_t bars, double fpb) const noexcept
{
    // From the bar line `bars` bars before the latest bar line seen, to it.
    // Bar lines older than the history (or before prepare()) are
    // extrapolated at the tempo of the bar in progress.
    if (bar_line_count_ == 0) {
        return std::llround(static_cast<double>(bars) * fpb);
    }
    const std::uint64_t known = std::min<std::uint64_t>(bar_line_count_, bar_history) - 1; // bars back on record
    const std::int64_t latest = bar_lines_[(bar_line_count_ - 1) % bar_history];
    if (bars <= known) {
        return latest - bar_lines_[(bar_line_count_ - 1 - bars) % bar_history];
    }
    const std::int64_t oldest = bar_lines_[(bar_line_count_ - 1 - known) % bar_history];
    return latest - oldest + std::llround(static_cast<double>(bars - known) * fpb);
}

std::uint32_t Engine::take_bars_now(std::size_t track, double fpb, std::int64_t* span) const noexcept
{
    std::uint32_t bars = default_take_bars;
    if (track < take_arms_.size() && take_arms_[track].bars > 0) {
        bars = take_arms_[track].bars; // KEEP N BARS (issue #98)
    } else if (listen_now_ != nullptr && track < listen_now_->tracks.size()) {
        bars = listen_now_->tracks[track].take_bars;
    }
    std::int64_t s = bar_span(bars, fpb);
    while (bars > 1 && s > take_limit_frames_) { // falls back to the longest that fits
        bars /= 2;
        s = bar_span(bars, fpb);
    }
    *span = std::min(s, take_limit_frames_); // not even 1 bar fits: the last 30 s
    return bars;
}

void Engine::stop_pressed(std::uint32_t track, std::uint8_t into, std::uint8_t keep_bars, std::int64_t now) noexcept
{
    if (track >= take_arms_.size()) {
        return;
    }
    TakeArm& arm = take_arms_[track];
    const GridState g = clock_->grid(); // at `now`
    arm.into = static_cast<std::uint8_t>(into > 0 ? 1 : 0); // STOP or STOP INTO B: the last press says where the take goes (issue #17)
    arm.bars = is_take_length(keep_bars) ? keep_bars : 0u; // KEEP N BARS (issue #98): the last press's length
    if (arm.armed) {
        keep_take(track, now, g, true); // STOP again: keep at once, cut here
        return;
    }
    arm.armed = true;
    ++armed_count_;
    const std::uint32_t per_bar = g.beats_per_bar == 0 ? 4u : g.beats_per_bar;
    const std::uint32_t in_bar = g.next_beat_in_bar();
    arm.beats_left = in_bar == 0 ? 1u : per_bar - in_bar + 1u; // boundaries to come, the bar line included
    std::int64_t span = 0;
    const std::uint32_t bars = take_bars_now(track, frames_per_bar(g, sample_rate_), &span);
    post(Event::make_take_armed(track, true, arm.beats_left, bars, now));
}

void Engine::take_beat(const GridState& g, std::int64_t at) noexcept
{
    const bool bar_line = g.next_beat_in_bar() == 0;
    for (std::size_t t = 0; t < take_arms_.size() && armed_count_ > 0; ++t) {
        TakeArm& arm = take_arms_[t];
        if (!arm.armed) {
            continue;
        }
        if (bar_line) {
            keep_take(t, at, g, false);
            continue;
        }
        if (arm.beats_left > 1) {
            --arm.beats_left;
        }
        std::int64_t span = 0;
        const std::uint32_t bars = take_bars_now(t, frames_per_bar(g, sample_rate_), &span);
        post(Event::make_take_armed(static_cast<std::uint32_t>(t), true, arm.beats_left, bars, at));
    }
}

void Engine::keep_take(std::size_t track, std::int64_t end, const GridState& g, bool at_press) noexcept
{
    TakeArm& arm = take_arms_[track];
    if (arm.armed) {
        arm.armed = false;
        --armed_count_;
    }
    arm.beats_left = 0;
    std::int64_t span = 0;
    const std::uint32_t bars = take_bars_now(track, frames_per_bar(g, sample_rate_), &span);
    const auto t = static_cast<std::uint32_t>(track);
    post(Event::make_take_armed(t, false, 0, bars, end));
    const ListenBuffer* buffer = nullptr;
    if (listen_now_ != nullptr && track < listen_now_->tracks.size()) {
        buffer = listen_now_->tracks[track].buffer.get(); // no count touched
    }
    if (buffer == nullptr || span <= 0) {
        post(Event::make_take(t, TakeResult::nothing_to_keep, bars, 0, 0, end, arm.into)); // no live source
        return;
    }
    TakeMark mark;
    mark.track = t;
    mark.bars = bars;
    mark.buffer = buffer;
    mark.start = end - span;
    mark.end = end;
    mark.tempo_bpm = g.tempo_bpm;
    mark.beats_per_bar = g.beats_per_bar == 0 ? 4u : g.beats_per_bar;
    mark.at_press = at_press;
    mark.into = arm.into;
    if (!take_marks_.try_push(mark)) {
        post(Event::make_take(t, TakeResult::lost, bars, 0, 0, end, arm.into));
    }
}

// ---- REC (issue #98, ADR 0121): a take from a press to a press ---------------

const ListenBuffer* Engine::listen_buffer_now(std::size_t track) const noexcept
{
    if (listen_now_ != nullptr && track < listen_now_->tracks.size()) {
        return listen_now_->tracks[track].buffer.get(); // no count touched
    }
    return nullptr;
}

void Engine::take_rec_pressed(std::uint32_t track, std::uint8_t into, std::int64_t now) noexcept
{
    if (track >= take_arms_.size()) {
        return;
    }
    TakeArm& arm = take_arms_[track];
    if (arm.recording) {
        // The second press stops it there; never past the take limit (the
        // cap is checked at the end of each block, a press may come first).
        const std::int64_t cap = arm.rec_start + take_limit_frames_;
        end_take_rec(track, std::min(now, cap), now > cap);
        return;
    }
    if (now - arm.rec_capped_at < std::llround(take_rec_grace_seconds * sample_rate_)) {
        return; // meant to stop the take the limit has just stopped
    }
    arm.recording = true;
    arm.rec_into = static_cast<std::uint8_t>(into > 0 ? 1 : 0);
    arm.rec_start = now;
    arm.rec_buffer = listen_buffer_now(track);
    ++take_recording_;
    post(Event::make_take_rec(track, true, false, arm.rec_into, now));
}

void Engine::end_take_rec(std::size_t track, std::int64_t end, bool capped) noexcept
{
    TakeArm& arm = take_arms_[track];
    if (!arm.recording) {
        return;
    }
    arm.recording = false;
    --take_recording_;
    if (capped) {
        arm.rec_capped_at = end;
    }
    const auto t = static_cast<std::uint32_t>(track);
    post(Event::make_take_rec(t, false, capped, arm.rec_into, end));
    const ListenBuffer* buffer = listen_buffer_now(track);
    if (buffer == nullptr || arm.rec_buffer == nullptr) {
        post(Event::make_take(t, TakeResult::nothing_to_keep, 0, 0, 0, end, arm.rec_into)); // no live source
        return;
    }
    if (buffer != arm.rec_buffer) {
        post(Event::make_take(t, TakeResult::lost, 0, 0, 0, end, arm.rec_into)); // the source changed meanwhile
        return;
    }
    const GridState g = clock_->grid();
    TakeMark mark;
    mark.track = t;
    mark.bars = 0; // free length
    mark.buffer = buffer;
    mark.start = arm.rec_start;
    mark.end = end;
    mark.tempo_bpm = g.tempo_bpm;
    mark.beats_per_bar = g.beats_per_bar == 0 ? 4u : g.beats_per_bar;
    mark.at_press = true;
    mark.into = arm.rec_into;
    if (!take_marks_.try_push(mark)) {
        post(Event::make_take(t, TakeResult::lost, 0, 0, 0, end, arm.rec_into));
    }
}

void Engine::take_rec_cap(std::int64_t block_end) noexcept
{
    for (std::size_t t = 0; t < take_arms_.size() && take_recording_ > 0; ++t) {
        const TakeArm& arm = take_arms_[t];
        if (arm.recording && block_end - arm.rec_start >= take_limit_frames_) {
            end_take_rec(t, arm.rec_start + take_limit_frames_, true); // keeps the full 30 s
        }
    }
}

// ---- Control side -----------------------------------------------------------

TakeLengthCheck Engine::set_take_length(std::size_t track, std::uint32_t bars)
{
    TakeLengthCheck c = check_take_length(bars);
    if (track >= track_count_ || !c.fits) {
        c.fits = false;
        return c;
    }
    std::lock_guard lock(tracks_mutex_);
    if (tracks_[track].take_bars != bars) {
        tracks_[track].take_bars = bars;
        publish_tracks_locked();
    }
    return c;
}

std::uint32_t Engine::take_length(std::size_t track) const
{
    if (track >= track_count_) {
        return 0;
    }
    std::lock_guard lock(tracks_mutex_);
    return tracks_[track].take_bars;
}

std::uint32_t Engine::effective_take_length(std::size_t track) const
{
    const std::uint32_t chosen = take_length(track);
    return chosen == 0 ? 0 : fitting_take_bars(chosen, tempo_bpm(), beats_per_bar(), listen_seconds_);
}

TakeInfo Engine::last_take(std::size_t track) const
{
    std::lock_guard lock(take_mutex_);
    return track < last_takes_.size() ? last_takes_[track] : TakeInfo{};
}

void Engine::set_take_sink(TakeSink* sink)
{
    // The copier calls it under take_mutex_, the root under shape_mutex_:
    // with both held, neither is in a call to the old sink.
    std::lock_guard take_lock(take_mutex_);
    std::lock_guard shape_lock(shape_mutex_);
    take_sink_ = sink;
    for (const auto& p : instruments_) {
        Instrument& in = *p;
        for (const SoundSlot sound : {SoundSlot::a, SoundSlot::b}) {
            in.sounds[index(sound)].take_root_posted = false; // a new sink hears the root of the take playing
            if (sink != nullptr && keyed_locked(in, sound)) {
                post_take_root_locked(in, sound, root_locked(in, sound));
            }
        }
    }
}

std::uint64_t Engine::expect_reloaded_take(const ReloadedTake& take)
{
    if (take.source == nullptr) {
        return 0;
    }
    std::lock_guard take_lock(take_mutex_); // next_take_id_
    std::lock_guard shape_lock(shape_mutex_);
    reloaded_ = take;
    reloaded_id_ = next_take_id_++;
    const std::uint64_t id = reloaded_id_;
    for (const auto& p : instruments_) {
        bool done = false;
        for (const SoundSlot sound : {SoundSlot::a, SoundSlot::b}) {
            if (keyed_locked(*p, sound) && given_source(*p, sound) == take.source) {
                // Already published (as A or B, on any track): taken up now, as if it had just been.
                take_up_reloaded_locked(*p, sound);
                republish_root_locked(*p, sound); // posts the key, and the root to the sink
                done = true;
                break;
            }
        }
        if (done) {
            break;
        }
    }
    return id;
}

void Engine::take_up_reloaded_locked(Instrument& in, SoundSlot sound)
{
    SoundState& s = in.sounds[index(sound)];
    s.take_source = reloaded_.source;
    s.take_source_id = reloaded_id_;
    s.take_root_posted = false;
    if (reloaded_.root_by_hand) {
        // The take's own root (speed 1); it moves with the varispeed from there.
        s.by_hand = true;
        const double pitch = static_cast<double>(reloaded_.note & 127) +
                             (std::isfinite(reloaded_.cents) ? reloaded_.cents : 0.0) / 100.0;
        s.hand_pitch = std::clamp(pitch, 0.0, 127.0);
        s.hand_semitones = 0.0;
    }
    reloaded_ = ReloadedTake{}; // the zone holds the source
    reloaded_id_ = 0;
}

void Engine::post_take_root_locked(Instrument& in, SoundSlot sound, const Root& root) noexcept
{
    SoundState& s = in.sounds[index(sound)];
    if (take_sink_ == nullptr || s.take_source == nullptr || !keyed_locked(in, sound) ||
        given_source(in, sound) != s.take_source || s.playing_source != s.take_source) {
        return;
    }
    // The take's own root: the shaped sound is moved by the varispeed's semitones.
    const double pitch = static_cast<double>(root.note) + root.cents / 100.0 - s.playing_shape.semitones;
    const double note = std::clamp(std::round(pitch), 0.0, 127.0);
    TakeRoot r;
    r.note = static_cast<std::uint8_t>(note);
    r.cents = std::round((pitch - note) * 100.0 * 100.0) / 100.0; // to a hundredth of a cent
    r.origin = root.origin;
    r.analyzing = s.analyzing;
    const TakeRoot& p = s.posted_take_root;
    if (s.take_root_posted && r.note == p.note && r.cents == p.cents && r.origin == p.origin &&
        r.analyzing == p.analyzing) {
        return;
    }
    s.posted_take_root = r;
    s.take_root_posted = true;
    try {
        take_sink_->take_root(s.take_source_id, r);
    } catch (...) {
        // Lost; the next change is posted.
    }
}

// ---- The copier ---------------------------------------------------------------

std::size_t Engine::copy_takes()
{
    if (closing_.load()) {
        return 0;
    }
    std::lock_guard lock(take_mutex_); // one consumer of take_marks_ at a time
    TakeMark mark;
    while (take_marks_.try_pop(mark)) {
        PendingTake p;
        p.mark = mark;
        {
            std::lock_guard tracks_lock(tracks_mutex_);
            // The buffer the mark was made on, if the track still has it (a
            // source change or prepare() since then loses the take).
            if (mark.track < tracks_.size() && tracks_[mark.track].buffer.get() == mark.buffer) {
                p.buffer = tracks_[mark.track].buffer;
                p.kind = tracks_[mark.track].source.kind;
            }
        }
        if (p.buffer == nullptr) {
            TakeInfo info;
            info.taken = true;
            info.result = TakeResult::lost;
            info.at_press = mark.at_press;
            info.into = mark.into == 1 ? SoundSlot::b : SoundSlot::a;
            info.bars = mark.bars;
            info.start = mark.start;
            info.end = mark.end;
            info.frames = mark.end - mark.start;
            post_take_locked(info, mark.track);
            continue;
        }
        pending_takes_.push_back(std::move(p));
    }
    std::size_t done = 0;
    for (std::size_t i = 0; i < pending_takes_.size();) {
        if (try_copy_locked(pending_takes_[i])) {
            pending_takes_.erase(pending_takes_.begin() + static_cast<std::ptrdiff_t>(i));
            ++done;
        } else {
            ++i;
        }
    }
    return done;
}

bool Engine::try_copy_locked(const PendingTake& take)
{
    const TakeMark& m = take.mark;
    const ListenBuffer& b = *take.buffer;
    TakeInfo info;
    info.taken = true;
    info.at_press = m.at_press;
    info.into = m.into == 1 ? SoundSlot::b : SoundSlot::a;
    info.bars = m.bars;
    info.start = m.start;
    info.end = m.end;
    info.frames = m.end - m.start;
    info.tempo_bpm = m.tempo_bpm;
    info.beats_per_bar = m.beats_per_bar;
    const std::int64_t latency = input_latency_.load(std::memory_order_relaxed);
    info.latency_known = latency >= 0;
    info.latency_frames = take.kind == SourceKind::input && latency > 0 ? latency : 0;
    if (take.kind == SourceKind::master) { // MAIN is late by the limiter (issue #51)
        info.latency_frames = static_cast<std::int64_t>(output_latency());
    }

    const auto still_listening = [&] {
        std::lock_guard tracks_lock(tracks_mutex_);
        return m.track < tracks_.size() && tracks_[m.track].buffer == take.buffer;
    };
    const std::int64_t written = b.written();
    // Buffer frame f is engine sample time start_time() + f; an input
    // arrives `latency` frames after it was played.
    const std::int64_t origin = written > 0 ? b.start_time() : 0;
    const std::int64_t from = m.start + info.latency_frames - origin;
    const std::int64_t to = m.end + info.latency_frames - origin;
    if (written == 0 || written < to) {
        if (still_listening()) {
            return false; // not all written yet: next time
        }
        info.result = TakeResult::lost; // the source changed before the take was heard
        post_take_locked(info, m.track);
        return true;
    }

    const std::int64_t n = info.frames;
    const std::uint32_t channels = b.channels();
    std::vector<float> data[2];
    for (std::uint32_t c = 0; c < channels; ++c) {
        data[c].assign(static_cast<std::size_t>(std::max<std::int64_t>(n, 0)), 0.0f);
    }
    const std::int64_t first = std::clamp<std::int64_t>(from, 0, std::max<std::int64_t>(to, 0));
    info.padded_frames = std::min(first - from, n); // the buffer did not hold the take's start
    if (to > first) {
        float* out[2] = {data[0].data() + info.padded_frames,
                         channels == 2 ? data[1].data() + info.padded_frames : nullptr};
        if (!b.read(first, static_cast<std::size_t>(to - first), out)) {
            info.result = TakeResult::lost; // overwritten before it was copied
            post_take_locked(info, m.track);
            return true;
        }
    }
    float side_peak[2] = {0.0f, 0.0f};
    for (std::uint32_t c = 0; c < channels; ++c) {
        for (const float x : data[c]) {
            side_peak[c] = std::max(side_peak[c], std::abs(x));
        }
        info.peak = std::max(info.peak, side_peak[c]);
    }
    info.peak_left = side_peak[0];
    info.peak_right = channels == 2 ? side_peak[1] : side_peak[0];
    if (n <= 0 || !(info.peak >= take_silence_)) {
        info.result = TakeResult::nothing_to_keep;
        post_take_locked(info, m.track);
        return true;
    }

    const double rate = b.sample_rate();
    info.sound = channels == 2 ? Sample::make_stereo(rate, data[0], data[1]) : Sample::make_mono(rate, data[0]);
    // SPEED 1x (ADR 0148): the take as is, its tempo stored with the shape;
    // a trim changes the duration, never the pitch.
    SoundShape shape = take_shape(n, rate, m.tempo_bpm, m.beats_per_bar);
    // Issue #294 (ADR 0337): a stereo SOUND IN take with one side silent
    // plays the other on both (an input pair with a source on one input).
    if (channels == 2 && take.kind == SourceKind::input) {
        info.channels = take_channels(info.peak_left, info.peak_right);
        shape.channels = info.channels;
    }
    info.shape = shape;
    info.result = TakeResult::kept;
    info.id = next_take_id_++;

    // To disk (issue #15): the sink queues it, before any root for it.
    if (take_sink_ != nullptr) {
        KeptTake kept;
        kept.id = info.id;
        kept.track = m.track;
        kept.sound = info.sound;
        kept.take_bars = m.bars;
        kept.bars = shape.bars;
        kept.tempo_bpm = m.tempo_bpm;
        kept.beats_per_bar = m.beats_per_bar;
        kept.at_press = m.at_press;
        kept.padded_frames = info.padded_frames;
        kept.kept_at = std::chrono::system_clock::now();
        try {
            take_sink_->take_kept(kept);
        } catch (...) {
            // The sink could not queue it: the take still becomes the sound.
        }
    }

    // STOP keeps into A, STOP INTO B into B (issue #17): the other sound stays as it is.
    const SoundSlot into = m.into == 1 ? SoundSlot::b : SoundSlot::a;
    info.into = into;
    SamplerSound kept;
    kept.source = info.sound;
    kept.sample = info.sound;
    kept.shape = shape;
    kept.shape_readout = ShapeReadout{};
    kept.loop = ZoneLoop{}; // a loop is frames of the old sound
    kept.root_key = 60;     // until key detection lands
    kept.fine_tune_cents = 0.0;
    if (takes_by_caller_.load(std::memory_order_acquire)) {
        // Issue #456: the caller lands it (apply_pending_take), as a step.
        landing_takes_.push_back({info, m.track, std::move(kept)});
        return true;
    }
    land_take_locked(info, m.track, std::move(kept));
    return true;
}

std::optional<Engine::PendingTakeLanding> Engine::pending_take() const
{
    std::lock_guard lock(take_mutex_);
    if (landing_takes_.empty()) {
        return std::nullopt;
    }
    return PendingTakeLanding{landing_takes_.front().track, landing_takes_.front().info.into};
}

bool Engine::apply_pending_take()
{
    if (closing_.load()) {
        return false;
    }
    std::lock_guard lock(take_mutex_);
    if (landing_takes_.empty()) {
        return false;
    }
    LandingTake t = std::move(landing_takes_.front());
    landing_takes_.erase(landing_takes_.begin());
    land_take_locked(t.info, t.track, std::move(t.sound));
    return true;
}

void Engine::land_take_locked(const TakeInfo& info, std::uint32_t track, SamplerSound kept)
{
    const SoundSlot into = info.into;
    {
        // Into the take's own track's zone (issue #29), its other settings kept.
        std::lock_guard shape_lock(shape_mutex_);
        Instrument& in = instrument(track);
        SamplerZone zone = in.given.zone;
        // Its roots go to the sink while it is the sound's source (post_take_root_locked).
        // A new A over a sound keeps the old A's time mode, playing the take
        // as it was played (issue #102, ADR 0127); the rest of A is the take's.
        if (into == SoundSlot::a && zone.source != nullptr && zone.shape.mode != kept.shape.mode) {
            kept.shape = in_time_mode(*info.sound, kept.shape, zone.shape.mode);
        }
        SoundState& s = in.sounds[index(into)];
        s.take_source = info.sound;
        s.take_source_id = info.id;
        s.take_root_posted = false;
        set_sound(zone, into, kept);
        publish_zone_locked(in, zone); // shaping, then key detection, as for any new sound
    }
    post_take_locked(info, track);
}

void Engine::post_take_locked(const TakeInfo& info, std::uint32_t track)
{
    if (track < last_takes_.size()) {
        last_takes_[track] = info;
    }
    const auto clamp32 = [](std::int64_t v) {
        return static_cast<std::uint32_t>(std::clamp<std::int64_t>(v, 0, 0xffffffffLL));
    };
    std::lock_guard shape_lock(shape_mutex_); // key_events_'s producers hold it
    if (!key_events_.try_push(Event::make_take(track, info.result, info.bars, clamp32(info.frames),
                                               clamp32(info.padded_frames), info.end,
                                               static_cast<std::uint8_t>(index(info.into)),
                                               static_cast<std::uint8_t>(info.channels)))) { // issue #294
        dropped_events_.fetch_add(1, std::memory_order_relaxed);
    }
}

} // namespace pun::engine
