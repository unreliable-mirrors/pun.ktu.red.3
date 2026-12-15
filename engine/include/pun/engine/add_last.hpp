// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// + ADD LAST (issue #35, ADR 0056, 0068): keeps what was just played. The
// notes played on a track over the last clip length (the MIDI always-
// listening buffer, played_notes.hpp) are aligned to the clip's bars,
// quantized to its step length and added to the clip as an overdub.
//
// Pure functions, control thread; Engine::add_last() puts them together
// with the buffer and the clip store.
//
// The window. It is one clip length long and ends at the bar line just
// passed at the press (a bar line exactly at the press counts as passed),
// or, for a press during the last beat of a bar, at the coming bar line, so
// that bar is included (ADR 0071; only the notes played up to the press are
// there to take):
//   - while the clip plays on the track, the clip's own bars: bar lines
//     every bar of the meter (ADR 0323) from the grid beat where the
//     clip's tick 0 last started
//     (its origin), and a played note lands at its position in the clip's
//     loop (song position minus the origin, modulo the clip's length), so a
//     phrase crossing the loop seam wraps into the clip;
//   - otherwise (the transport stopped, or another clip or none playing),
//     the bar grid's bars, and the window's first bar is the clip's first.
//
// Placement of each note (T = the clip's step length in ticks):
//   - start: rounded to the nearest step line, a half step rounding up
//     (later). A note is in the window when its rounded start is, so a note
//     played up to half a step before the window lands on its first step,
//     and one played in the window's last half step lands on the first
//     step of the next pass: it wraps to the clip's start.
//   - length: its end is rounded to the nearest step line the same way;
//     at least one step. A note still held ends at the press. A note that
//     runs past the clip's end is cut there (the clip model's rule; it does
//     not wrap round to the start).
//   - velocity: 0..1 as played, to 1..127 (rounded).
// Notes of one pitch landing on one step: the later played wins (the clip
// model keeps the last given).

#include <pun/engine/clip.hpp>
#include <pun/engine/played_notes.hpp>

#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace pun::engine {

// A track's current clip, as the audio thread last left it
// (Engine::track_clip()).
struct TrackClip {
    ClipId playing = no_clip;  // the clip playing on the track (no_clip: none)
    double origin_beat = 0.0;  // playing: the grid beat its tick 0 last started at
    ClipId pending = no_clip;  // a launch waiting (a parked clip waits for the transport)
    std::uint32_t repoints = 0; // clip repoints the audio thread has resolved on the track (issue #39)
    std::uint32_t scene = 0;    // the scene (SceneId) whose launch started `playing` (0: none, a clip launch; issue #59)
    std::uint32_t pending_scene = 0; // the scene whose launch `pending` waits with (0: none)

    // What + ADD LAST adds to: the clip playing, else the one waiting.
    [[nodiscard]] ClipId current() const noexcept { return playing != no_clip ? playing : pending; }
};

// + ADD LAST's length for a new clip (ADR 0404, issue #372): 1, 2, 4 or 8
// bars, 2 by default. The set keeps it (SetTransport::add_last_bars,
// Engine::add_last_bars).
inline constexpr std::array<std::uint32_t, 4> add_last_lengths{1, 2, 4, 8};
inline constexpr std::uint32_t add_last_default_bars = 2;
// `bars` if it is one of add_last_lengths, else the default.
[[nodiscard]] constexpr std::uint32_t add_last_length_or_default(std::uint32_t bars) noexcept
{
    for (const auto l : add_last_lengths) {
        if (l == bars) {
            return bars;
        }
    }
    return add_last_default_bars;
}

struct AddLastOptions {
    ClipId clip = no_clip;                 // the clip to add to (no_clip: the track's current clip)
    std::uint32_t new_bars = add_last_default_bars; // with no clip: the new clip's length, in bars of the set's meter
    StepLength new_step = StepLength::sixteenth; // and its step length
};

// What one press did: one new clip version (or a new clip), or nothing.
struct AddLastResult {
    ClipId clip = no_clip;         // the clip added to or made (no_clip: nothing added)
    bool created = false;          // a new clip (version 1)
    std::uint64_t version = 0;     // the version made
    std::uint64_t previous_version = 0; // the version it replaced (0: created / nothing added)
    std::shared_ptr<const Clip> previous; // that version itself (for undo, issue #37)
    std::size_t added = 0;         // notes placed
    double from_beat = 0.0;        // the window (grid beats)
    double to_beat = 0.0;
    // Shared clips (issue #39): the clip was used elsewhere and not LINKED,
    // so the notes went into a copy (`clip`, version 1) of `copied_from`
    // (`previous` is the original's version), kept by `kept_by`.
    ClipId copied_from = no_clip;
    std::vector<std::uint32_t> kept_by;
};

// Grid beats.
struct AddLastWindow {
    double from_beat = 0.0;   // the window's start (the end minus the clip's length)
    double to_beat = 0.0;     // its end: the bar line just passed (the coming one in a bar's last beat)
    double anchor_beat = 0.0; // a grid beat where clip tick 0 falls (the origin, or from_beat)
    double press_beat = 0.0;  // the press: where a held note ends
};

// The window for a clip of `length_beats` beats at a press at grid beat
// `press_beat`. Bar lines are of the meter, `beats_per_bar` beats (ADR
// 0323): `playing` (the clip plays on the track, its tick 0 last at grid
// beat `origin_beat`), counted from the origin; else the grid's, from the
// meter anchor `meter_beat`. The window is the clip's length either way.
[[nodiscard]] AddLastWindow add_last_window(double press_beat, std::uint32_t length_beats, bool playing,
                                            double origin_beat, std::uint32_t beats_per_bar = clip_beats_per_bar,
                                            double meter_beat = 0.0) noexcept;

// The played notes (any order; Engine::notes_played over
// [from_beat - half a step, to_beat) gives every candidate) placed in a
// clip of `clip_length` ticks at `step`, as the header says. Notes whose
// rounded start is outside the window are left out.
[[nodiscard]] std::vector<ClipNote> place_played_notes(std::span<const PlayedNote> played, const AddLastWindow& window,
                                                       ClipTick clip_length, StepLength step);
// The same, rounding to a grid of `quantum` ticks (at least 1) instead of
// the step length (● REC with quantize off, issue #36: quantum 1, a tick).
[[nodiscard]] std::vector<ClipNote> place_played_notes(std::span<const PlayedNote> played, const AddLastWindow& window,
                                                       ClipTick clip_length, ClipTick quantum);

} // namespace pun::engine
