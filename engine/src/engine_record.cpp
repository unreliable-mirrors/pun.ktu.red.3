// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// ● REC into a clip (issue #36; see record.hpp and engine.hpp): the
// Engine's REC members.
//
// Audio thread: arm, count down, start and stop on the bar line
// (rec_pressed, rec_beat, rec_end, rec_disarm). No allocation, locks or
// waiting: the phase goes out through a per-track seqlock, the states on the
// event queue.
//
// Control thread: press_rec (the clip, the transport) and update_recording
// (the pass's notes into the clip, a version at a time; one undo step).

#include <pun/engine/engine.hpp>

#include <algorithm>
#include <cmath>
#include <thread>
#include <utility>

namespace pun::engine {

namespace {

// REPL clears this far ahead of the playhead while a pass runs, so an old
// note is gone before it would play (the final version clears only what
// was passed).
constexpr double clear_ahead_beats = 1.0;

std::int64_t floor_mod(std::int64_t value, std::int64_t length) noexcept
{
    const std::int64_t m = value % length;
    return m < 0 ? m + length : m;
}

// Beat boundaries still to come up to the next bar line, the bar line
// included (as STOP's countdown).
std::uint32_t boundaries_to_bar(const GridState& g) noexcept
{
    const std::uint32_t per_bar = g.beats_per_bar == 0 ? 4u : g.beats_per_bar;
    const std::uint32_t in_bar = g.next_beat_in_bar();
    return in_bar == 0 ? 1u : per_bar - in_bar + 1u;
}

} // namespace

ClipContents clear_passed(ClipContents contents, ClipTick from, std::int64_t length)
{
    const auto len = static_cast<std::int64_t>(contents.length_ticks());
    if (length <= 0 || len <= 0) {
        return normalize(std::move(contents));
    }
    if (length >= len) {
        contents.notes.clear();
        return normalize(std::move(contents));
    }
    const std::int64_t a = floor_mod(static_cast<std::int64_t>(from), len);
    // At most two ranges of the loop: [a, b) and, wrapping, [0, c).
    const std::int64_t b = std::min(a + length, len);
    const std::int64_t c = a + length > len ? a + length - len : 0;
    std::vector<ClipNote> kept;
    kept.reserve(contents.notes.size());
    for (ClipNote n : contents.notes) {
        const auto s = static_cast<std::int64_t>(n.start);
        const std::int64_t e = s + static_cast<std::int64_t>(n.length);
        if ((s >= a && s < b) || s < c) {
            continue; // starts in a step passed
        }
        std::int64_t cut = e;
        if (s < a && e > a) {
            cut = a; // sounds into the passed range: cut where it begins
        }
        n.length = static_cast<ClipTick>(std::max<std::int64_t>(cut - s, 1));
        kept.push_back(n);
    }
    contents.notes = std::move(kept);
    return normalize(std::move(contents));
}

// ---- Audio thread -----------------------------------------------------------

void Engine::post_rec(EventType type, std::size_t track, std::int64_t at, bool stopping) noexcept
{
    const RecArm& a = rec_arms_[track];
    const bool armed = type == EventType::rec_armed && (a.phase == RecPhase::armed || a.phase == RecPhase::stopping);
    RecEvent e{};
    e.pass = a.pass;
    e.beats_left = armed ? a.beats_left : 0;
    e.track = static_cast<std::uint8_t>(track);
    e.armed = armed;
    e.stopping = stopping;
    post(Event::make_rec(type, e, at));
}

void Engine::publish_rec(std::size_t track) noexcept
{
    const RecArm& a = rec_arms_[track];
    SharedRec& s = shared_recs_[track];
    // Seqlock writer (one writer at a time: the audio thread, or prepare()).
    const std::uint32_t seq = s.seq.load(std::memory_order_relaxed);
    s.seq.store(seq + 1, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    s.phase.store(static_cast<std::uint8_t>(a.phase), std::memory_order_relaxed);
    s.pass.store(a.pass, std::memory_order_relaxed);
    s.start_beat.store(a.start_beat, std::memory_order_relaxed);
    s.seq.store(seq + 2, std::memory_order_release);
}

void Engine::publish_rec_ended(std::size_t track, double stop_beat, bool started) noexcept
{
    const RecArm& a = rec_arms_[track];
    SharedRec& s = shared_recs_[track];
    const std::uint32_t seq = s.seq.load(std::memory_order_relaxed);
    s.seq.store(seq + 1, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    s.phase.store(static_cast<std::uint8_t>(a.phase), std::memory_order_relaxed);
    s.pass.store(a.pass, std::memory_order_relaxed);
    s.start_beat.store(a.start_beat, std::memory_order_relaxed);
    s.ended_pass.store(a.pass, std::memory_order_relaxed);
    s.ended_start.store(a.start_beat, std::memory_order_relaxed);
    s.ended_stop.store(stop_beat, std::memory_order_relaxed);
    s.ended_started.store(started, std::memory_order_relaxed);
    s.seq.store(seq + 2, std::memory_order_release);
}

void Engine::rec_pressed(std::uint32_t track, std::int64_t now) noexcept
{
    if (track >= rec_arms_.size()) {
        return;
    }
    RecArm& a = rec_arms_[track];
    const GridState g = clock_->grid(); // at `now`
    switch (a.phase) {
    case RecPhase::idle:
        a.phase = RecPhase::armed;
        a.beats_left = boundaries_to_bar(g);
        a.start_beat = static_cast<double>(g.next_beat + static_cast<std::int64_t>(a.beats_left) - 1);
        ++a.pass;
        ++rec_counting_;
        ++rec_active_;
        publish_rec(track);
        post_rec(EventType::rec_armed, track, now);
        break;
    case RecPhase::armed:
        rec_disarm(track, now); // pressed again before the bar line: cancelled
        break;
    case RecPhase::recording:
        a.phase = RecPhase::stopping;
        a.beats_left = boundaries_to_bar(g);
        ++rec_counting_;
        publish_rec(track);
        post_rec(EventType::rec_armed, track, now, true);
        break;
    case RecPhase::stopping:
        rec_end(track, now, g.beat_position); // pressed twice: stops at once
        break;
    }
}

void Engine::rec_beat(const GridState& g, std::int64_t at) noexcept
{
    const bool bar_line = g.next_beat_in_bar() == 0;
    for (std::size_t t = 0; t < rec_arms_.size() && rec_counting_ > 0; ++t) {
        RecArm& a = rec_arms_[t];
        if (a.phase != RecPhase::armed && a.phase != RecPhase::stopping) {
            continue;
        }
        if (bar_line) {
            if (a.phase == RecPhase::stopping) {
                rec_end(t, at, static_cast<double>(g.next_beat));
                continue;
            }
            a.phase = RecPhase::recording;
            a.beats_left = 0;
            a.start_beat = static_cast<double>(g.next_beat);
            --rec_counting_;
            publish_rec(t);
            post_rec(EventType::rec_armed, t, at);
            post_rec(EventType::rec_started, t, at);
            continue;
        }
        if (a.beats_left > 1) {
            --a.beats_left;
        }
        post_rec(EventType::rec_armed, t, at, a.phase == RecPhase::stopping);
    }
}

void Engine::rec_end(std::size_t track, std::int64_t at, double stop_beat) noexcept
{
    RecArm& a = rec_arms_[track];
    const bool was_stopping = a.phase == RecPhase::stopping;
    if (a.phase == RecPhase::idle) {
        return;
    }
    if (was_stopping) {
        --rec_counting_;
    }
    --rec_active_;
    a.phase = RecPhase::idle;
    a.beats_left = 0;
    publish_rec_ended(track, std::max(stop_beat, a.start_beat), true);
    if (was_stopping) {
        post_rec(EventType::rec_armed, track, at, true);
    }
    post_rec(EventType::rec_stopped, track, at);
}

void Engine::rec_disarm(std::size_t track, std::int64_t at) noexcept
{
    RecArm& a = rec_arms_[track];
    if (a.phase != RecPhase::armed) {
        return;
    }
    --rec_counting_;
    --rec_active_;
    a.phase = RecPhase::idle;
    a.beats_left = 0;
    publish_rec_ended(track, a.start_beat, false);
    post_rec(EventType::rec_armed, track, at);
}

void Engine::rec_transport_stopped(std::int64_t now) noexcept
{
    const double beat = clock_->grid().beat_position;
    for (std::size_t t = 0; t < rec_arms_.size() && rec_active_ > 0; ++t) {
        if (rec_arms_[t].phase == RecPhase::armed) {
            rec_disarm(t, now);
        } else if (rec_arms_[t].phase != RecPhase::idle) {
            rec_end(t, now, beat);
        }
    }
}

// ---- Other threads ----------------------------------------------------------

Engine::RecShot Engine::read_rec(std::size_t track) const noexcept
{
    RecShot r;
    if (track >= rec_arms_.size()) {
        return r;
    }
    const SharedRec& s = shared_recs_[track];
    for (;;) {
        const std::uint32_t before = s.seq.load(std::memory_order_acquire);
        if ((before & 1u) != 0) {
            std::this_thread::yield(); // the audio thread is writing: a few stores
            continue;
        }
        r.status.phase = static_cast<RecPhase>(s.phase.load(std::memory_order_relaxed));
        r.status.pass = s.pass.load(std::memory_order_relaxed);
        r.status.start_beat = s.start_beat.load(std::memory_order_relaxed);
        r.ended_pass = s.ended_pass.load(std::memory_order_relaxed);
        r.ended_start = s.ended_start.load(std::memory_order_relaxed);
        r.ended_stop = s.ended_stop.load(std::memory_order_relaxed);
        r.ended_started = s.ended_started.load(std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_acquire);
        if (s.seq.load(std::memory_order_relaxed) == before) {
            return r;
        }
    }
}

RecStatus Engine::rec_status(std::size_t track) const noexcept
{
    return read_rec(track).status;
}

bool Engine::press_rec(std::size_t track, const RecordOptions& options)
{
    if (track >= rec_controls_.size()) {
        return false;
    }
    const bool arming = rec_status(track).phase == RecPhase::idle;
    if (arming) {
        // This press arms: the clip the pass records into, and the transport.
        RecControl& c = rec_controls_[track];
        c.next = options;
        ClipId clip = current_track_clip(track).current();
        c.next_copied_from.reset();
        if (const std::shared_ptr<const Clip> shared = clip_store_.get(clip);
            shared != nullptr && !clip_store_.linked(clip) &&
            clip_usage(clip).used_besides(track)) {
            // Used elsewhere (issue #39): the pass records into a copy for
            // this track; the others keep the original.
            const ClipId copy = copy_for(track, shared, shared->contents(), false);
            if (copy == no_clip) {
                return false;
            }
            clip = copy;
            c.next_copied_from = shared;
        }
        if (clip == no_clip || clip_store_.get(clip) == nullptr) {
            ClipContents contents;
            // Whole bars of the set's meter (ADR 0323): 1 bar in 3/4 is 3 beats.
            contents.beats = clip_beats_for_bars(options.new_bars, set_meter());
            contents.step = options.new_step;
            clip = clip_store_.create(std::move(contents));
            c.next_created = true;
            (void)launch_clip(track, clip, LaunchQuantize::bar); // starts on the bar line the pass starts on
        } else {
            c.next_created = false;
        }
        c.next_clip = clip;
        // Starts on that bar line too: no count-in, and one in progress ends (issue #78).
        if (transport_mode() == transport_stopped || count_in_beats_left() > 0) {
            (void)push_command(Command::make_transport(TransportAction::start, 0, false));
        }
    }
    if (push_command(Command::make_rec(static_cast<std::uint32_t>(track)))) {
        return true;
    }
    if (arming) {
        RecControl& c = rec_controls_[track];
        if (c.next_copied_from != nullptr) { // not armed after all: back to the shared clip (issue #39)
            const ClipId copy = c.next_clip;
            c.next_clip = no_clip;
            (void)back_to_original(track, copy, c.next_copied_from->id());
            c.next_copied_from.reset();
        }
        c.next_clip = no_clip; // not armed after all: its clip is free to edit (issue #37)
    }
    return false;
}

RecordResult Engine::last_record(std::size_t track) const
{
    return track < rec_controls_.size() ? rec_controls_[track].last : RecordResult{};
}

std::vector<RecordResult> Engine::update_recording()
{
    std::vector<RecordResult> done;
    (void)drop_unused_copies(); // copies an undo let go of (issue #39)
    for (std::size_t t = 0; t < rec_controls_.size(); ++t) {
        RecControl& c = rec_controls_[t];
        const RecShot s = read_rec(t);
        if (c.pass.active && s.ended_pass == c.pass.pass) {
            rec_collect(t, c, s.ended_stop, true, s.ended_started);
            done.push_back(c.last);
        }
        if (!c.pass.active && s.status.pass != c.pass.pass) {
            // A pass the audio thread armed (it may have ended already).
            const bool ended = s.ended_pass == s.status.pass;
            rec_begin(t, c, s.status.pass, ended ? s.ended_start : s.status.start_beat);
            if (ended) {
                rec_collect(t, c, s.ended_stop, true, s.ended_started);
                done.push_back(c.last);
            }
        }
        if (c.pass.active) {
            const bool started = s.status.phase == RecPhase::recording || s.status.phase == RecPhase::stopping;
            rec_collect(t, c, grid_beat_position(), false, started);
        }
    }
    return done;
}

void Engine::rec_begin(std::size_t track, RecControl& c, std::uint32_t pass, double start_beat)
{
    RecPass p;
    p.active = true;
    p.pass = pass;
    p.options = c.next;
    p.clip = c.next_clip != no_clip ? c.next_clip : current_track_clip(track).current();
    p.created = c.next_clip != no_clip && c.next_created;
    if (c.next_clip != no_clip) {
        p.copied_from = std::move(c.next_copied_from); // issue #39
    }
    c.next_copied_from.reset();
    p.base = p.clip != no_clip ? clip_store_.get(p.clip) : nullptr;
    p.start_beat = start_beat;
    p.origin_beat = start_beat; // until the clip plays: it starts on the pass's bar line
    c.next_clip = no_clip;
    c.next_created = false;
    c.pass = std::move(p);
}

void Engine::rec_collect(std::size_t track, RecControl& c, double end_beat, bool final, bool started)
{
    RecPass& p = c.pass;
    std::size_t added = 0;
    std::size_t cleared = 0;
    bool changed = false;
    if (p.base != nullptr) {
        const auto len = static_cast<std::int64_t>(p.base->length_ticks());
        const ClipTick quantum = p.options.quantize ? ticks_per_step(p.base->step()) : ClipTick{1};
        const double tpb = static_cast<double>(ticks_per_beat);
        const TrackClip tc = current_track_clip(track);
        if (tc.playing == p.clip) {
            p.origin_beat = tc.origin_beat; // the clip's own loop (ADR 0068)
        }
        const double origin = p.origin_beat;
        const double quantum_beats = static_cast<double>(quantum) / tpb;

        ClipContents contents = p.base->contents();
        const std::size_t base_count = contents.notes.size();
        if (p.options.mode == RecordMode::replace) {
            // The steps passed (a beat ahead while the pass runs; only what was
            // recorded over at the end). A pass that never started passed none.
            const double clear_to = final ? (started ? end_beat : p.start_beat) : end_beat + clear_ahead_beats;
            if (clear_to > p.start_beat) {
                const std::int64_t from = floor_mod(std::llround((p.start_beat - origin) * tpb), len);
                const std::int64_t length = std::llround((clear_to - p.start_beat) * tpb);
                contents = clear_passed(std::move(contents), static_cast<ClipTick>(from), length);
            }
            cleared = base_count - std::min(base_count, contents.notes.size());
        }

        std::vector<std::pair<std::int64_t, ClipNote>> provisional;
        if (started && end_beat > p.start_beat - quantum_beats / 2.0) {
            AddLastWindow w;
            w.from_beat = p.start_beat;
            // The last quantize line at or before the end, on the clip's grid.
            w.to_beat = origin + std::floor((end_beat - origin) / quantum_beats + 1e-6) * quantum_beats;
            w.anchor_beat = origin;
            w.press_beat = end_beat; // where a held note ends
            const std::vector<PlayedNote> played = notes_played(track, p.start_beat - quantum_beats / 2.0, end_beat);
            for (const PlayedNote& n : played) {
                const std::pair<std::int64_t, std::uint8_t> key{n.on_time, n.pitch};
                if (std::binary_search(p.fixed_keys.begin(), p.fixed_keys.end(), key)) {
                    continue; // placed for good already
                }
                PlayedNote m = n;
                if (final && (m.held || m.off_beat > end_beat)) {
                    m.held = false; // the pass ends it
                    m.off_beat = std::max(end_beat, m.on_beat);
                }
                const std::vector<ClipNote> placed =
                    place_played_notes(std::span<const PlayedNote>(&m, 1), w, static_cast<ClipTick>(len), quantum);
                if (placed.empty()) {
                    continue; // outside the pass (or not yet: rounds past the end)
                }
                if (m.held) {
                    provisional.emplace_back(m.on_time, placed.front());
                } else {
                    p.fixed.emplace_back(m.on_time, placed.front());
                    p.fixed_keys.insert(std::upper_bound(p.fixed_keys.begin(), p.fixed_keys.end(), key), key);
                }
            }
        }
        // The pass's notes after the clip's, in the order played: a later note
        // on the same pitch and tick wins.
        std::vector<std::pair<std::int64_t, ClipNote>> all = p.fixed;
        all.insert(all.end(), provisional.begin(), provisional.end());
        std::stable_sort(all.begin(), all.end(),
                         [](const auto& a, const auto& b) { return a.first < b.first; });
        for (const auto& [time, note] : all) {
            contents.notes.push_back(note);
        }
        added = all.size();
        contents = normalize(std::move(contents));

        const bool differs = p.any_published ? contents != p.published : contents != p.base->contents();
        if (differs) {
            if (clip_store_.update(p.clip, contents)) {
                p.published = contents;
                p.any_published = true;
            }
        }
        changed = contents != p.base->contents();
    }
    if (!final) {
        return;
    }
    RecordResult r;
    r.track = track;
    r.pass = p.pass;
    r.clip = p.clip;
    r.created = p.created;
    r.started = started;
    r.changed = changed;
    r.mode = p.options.mode;
    r.added = added;
    r.cleared = cleared;
    r.from_beat = p.start_beat;
    r.to_beat = started ? std::max(end_beat, p.start_beat) : p.start_beat;
    if (p.base != nullptr) {
        r.previous_version = p.base->version();
        const std::shared_ptr<const Clip> now = clip_store_.get(p.clip);
        r.version = now != nullptr ? now->version() : 0;
        if (p.copied_from != nullptr) {
            // Into a copy of a shared clip (issue #39).
            if (changed && now != nullptr) {
                clip_history_.push_copy(p.copied_from, now, track); // undo goes back to the shared clip
                r.copied_from = p.copied_from->id();
                std::vector<std::uint32_t> tracks = clip_tracks(r.copied_from);
                tracks.erase(std::remove(tracks.begin(), tracks.end(), static_cast<std::uint32_t>(track)),
                             tracks.end());
                r.kept_by = std::move(tracks);
            } else {
                // Nothing recorded: the track goes back to the shared clip, the copy goes.
                (void)back_to_original(track, p.clip, p.copied_from->id());
                r.clip = p.copied_from->id();
                const std::shared_ptr<const Clip> original = clip_store_.get(r.clip);
                r.version = original != nullptr ? original->version() : 0;
            }
        } else if (changed && now != nullptr) {
            clip_history_.push(p.base, now); // the whole pass: one undo step (issue #37)
        }
        r.previous = std::move(p.base);
    }
    c.last = std::move(r);
    const std::uint32_t pass = p.pass;
    p = RecPass{};
    p.pass = pass; // taken up and finished
}

} // namespace pun::engine
