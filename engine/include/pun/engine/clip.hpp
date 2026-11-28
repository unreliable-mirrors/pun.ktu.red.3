// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The clip model (issue #31, ADR 0043, 0056): a MIDI clip, its own object
// outside any scene, edited as a step grid.
//
// Time inside a clip is in ticks, 960 per quarter note (beat). 960 divides
// every step length the CLIP BAR offers exactly:
//   1/8 = 480, 1/16 = 240, 1/32 = 120 ticks,
//   1/8T = 320, 1/16T = 160, 1/32T = 80 ticks.
// A bar is 4 beats (the 4/4 time-signature stub, clock.hpp), 3840 ticks.
//
// Notes are the truth; steps are only a view of them (see the step-view
// functions below). The step length is a property of the clip's view and
// changing it never moves a note.
//
// A Clip is immutable: once built it is never changed, so the audio thread
// can read it with no lock. An edit builds a new ClipContents (the step-view
// functions are pure: contents in, contents out) and the ClipStore turns it
// into a new Clip version and publishes it (clip_store.hpp).
//
// Normalisation (done when a Clip is built, and by normalize()):
//   - bars is clamped to 1..max_bars;
//   - velocity is clamped to 1..127, a length below one tick becomes one tick;
//   - notes above pitch 127 or starting at or after the clip's end are
//     dropped; notes running past the end are cut there;
//   - notes are sorted by start, then pitch (playback scans them in order);
//   - notes of the same pitch never overlap: an earlier note is cut short
//     where a later one of the same pitch starts, and of two notes of the
//     same pitch starting on the same tick only the last one given is kept;
//   - rows (pitches added with + ROW) above 127 are dropped; the rest are
//     sorted high to low, each once.

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace pun::engine {

using ClipTick = std::uint32_t;
using ClipId = std::uint32_t;

inline constexpr ClipId no_clip = 0; // ids start at 1

inline constexpr ClipTick ticks_per_beat = 960;
inline constexpr std::uint32_t clip_beats_per_bar = 4; // 4/4 stub, as the bar grid
inline constexpr ClipTick ticks_per_bar = ticks_per_beat * clip_beats_per_bar;

enum class StepLength : std::uint8_t {
    sixteenth, // the default
    eighth,
    thirty_second,
    eighth_triplet,
    sixteenth_triplet,
    thirty_second_triplet,
    quarter, // ADR 0152: 1/4, 1/2 and 1 bar; no triplets of them
    half,
    bar,
};

[[nodiscard]] constexpr ClipTick ticks_per_step(StepLength step) noexcept
{
    switch (step) {
    case StepLength::eighth: return ticks_per_beat / 2;
    case StepLength::sixteenth: return ticks_per_beat / 4;
    case StepLength::thirty_second: return ticks_per_beat / 8;
    case StepLength::eighth_triplet: return ticks_per_beat / 3;
    case StepLength::sixteenth_triplet: return ticks_per_beat / 6;
    case StepLength::thirty_second_triplet: return ticks_per_beat / 12;
    case StepLength::quarter: return ticks_per_beat;
    case StepLength::half: return ticks_per_beat * 2;
    case StepLength::bar: return ticks_per_bar;
    }
    return ticks_per_beat / 4;
}

[[nodiscard]] constexpr bool is_triplet(StepLength step) noexcept
{
    return step == StepLength::eighth_triplet || step == StepLength::sixteenth_triplet ||
           step == StepLength::thirty_second_triplet;
}

// Launch quantize (issue #33, ADR 0004, 0056): where a launch or a stop
// takes effect. A clip's own setting is `project` unless set: it then follows
// the project's (Engine::set_launch_quantize; bar by default).
enum class LaunchQuantize : std::uint8_t {
    project,   // a clip's: follow the project's (as the project's own: bar)
    bar,       // the next bar line (the default)
    beat,      // the next beat
    immediate, // at once (at the transport's start while it is stopped)
};

struct ClipNote {
    std::uint8_t pitch = 60;     // MIDI note 0..127
    ClipTick start = 0;          // ticks from the clip's start
    ClipTick length = 240;       // ticks, at least 1
    std::uint8_t velocity = 100; // 1..127
    bool accent = false;

    [[nodiscard]] constexpr ClipTick end() const noexcept { return start + length; }
    friend constexpr bool operator==(const ClipNote&, const ClipNote&) = default;
};

// What a clip is made of, as a plain value: what edits work on.
struct ClipContents {
    static constexpr std::uint32_t max_bars = 64;

    std::string name;
    std::uint32_t bars = 1;
    StepLength step = StepLength::sixteenth;
    std::vector<ClipNote> notes;
    LaunchQuantize quantize = LaunchQuantize::project; // its launch quantize (issue #33)
    // Rows added by hand (+ ROW, issue #37): shown even with no notes in
    // them, until the row is cleared. High to low. A pitch with notes is a
    // row anyway (used_pitches()); clip_edit.hpp's row_pitches() gives both.
    std::vector<std::uint8_t> rows;

    [[nodiscard]] ClipTick length_ticks() const noexcept { return bars * ticks_per_bar; }
    friend bool operator==(const ClipContents&, const ClipContents&) = default;
};

// Applies the rules in the header comment. Idempotent.
[[nodiscard]] ClipContents normalize(ClipContents contents);

// One immutable version of a clip. Built on the control thread; the audio
// thread reads it through a ClipSet snapshot (clip_store.hpp).
class Clip {
public:
    Clip(ClipId id, std::uint64_t version, ClipContents contents);

    Clip(const Clip&) = delete;
    Clip& operator=(const Clip&) = delete;

    [[nodiscard]] ClipId id() const noexcept { return id_; }
    // 1 for a new clip, +1 for every edit.
    [[nodiscard]] std::uint64_t version() const noexcept { return version_; }
    [[nodiscard]] const ClipContents& contents() const noexcept { return contents_; }
    [[nodiscard]] const std::string& name() const noexcept { return contents_.name; }
    [[nodiscard]] std::uint32_t bars() const noexcept { return contents_.bars; }
    [[nodiscard]] StepLength step() const noexcept { return contents_.step; }
    [[nodiscard]] LaunchQuantize quantize() const noexcept { return contents_.quantize; }
    [[nodiscard]] ClipTick length_ticks() const noexcept { return contents_.length_ticks(); }
    // Sorted by start, then pitch; same-pitch notes never overlap.
    [[nodiscard]] std::span<const ClipNote> notes() const noexcept { return contents_.notes; }

    // Audio-thread safe: the index of the first note starting at or after
    // `tick` (notes().size() if none). A binary search, no allocation.
    [[nodiscard]] std::size_t first_note_at_or_after(ClipTick tick) const noexcept;

private:
    ClipId id_;
    std::uint64_t version_;
    ClipContents contents_;
};

// ---------------------------------------------------------------------------
// The step view (ADR 0056). Pure functions on ClipContents, control thread.
//
// Step s of a clip covers ticks [s * T, (s + 1) * T), T = ticks_per_step.
// A note shows in its row (its pitch) as a `start` cell in the step that
// holds its start tick, and as `tie` cells in every later step it still
// sounds in (the CLIP BAR joins them across the gap). A note that doesn't
// start on a step line still shows in the step holding its start
// (`on_grid` false). If several notes of a row start within one step, the
// cell shows the first.
//
// The editing functions address a note by its row and the step its start
// falls in, and return new contents (normalised). Everything else stays as
// it was. Steps out of the clip leave the contents unchanged.
// ---------------------------------------------------------------------------

enum class StepCellKind : std::uint8_t {
    off,
    start, // a note starts in this step
    tie,   // a note started in an earlier step still sounds
};

struct StepCell {
    StepCellKind kind = StepCellKind::off;
    std::uint8_t velocity = 0; // of the note shown (0 when off)
    bool accent = false;
    bool on_grid = true; // start cells: the note starts exactly on the step line
    friend constexpr bool operator==(const StepCell&, const StepCell&) = default;
};

[[nodiscard]] std::uint32_t step_count(const ClipContents& contents) noexcept;

// The cells of one row (pitch), one per step of the clip.
[[nodiscard]] std::vector<StepCell> row_steps(const ClipContents& contents, std::uint8_t pitch);

// The pitches that have notes, high to low (the USED NOTES rows).
[[nodiscard]] std::vector<std::uint8_t> used_pitches(const ClipContents& contents);

// Tap: a step with notes of this row starting in it loses them; any other
// step (off, or a tie) gets a new one-step note there, cutting short a note
// that was sounding through it.
[[nodiscard]] ClipContents toggle_step(ClipContents contents, std::uint8_t pitch, std::uint32_t step,
                                       std::uint8_t velocity = 100, bool accent = false);

// Drag sideways: the note starting in `step` becomes `length_steps` steps
// long (at least 1, cut at the clip's end), measured from the step line.
// Notes of the same row it now runs over are removed. No note: unchanged.
[[nodiscard]] ClipContents set_step_length(ClipContents contents, std::uint8_t pitch, std::uint32_t step,
                                           std::uint32_t length_steps);

// Drag up or down: the velocity of the notes of this row starting in `step`.
[[nodiscard]] ClipContents set_step_velocity(ClipContents contents, std::uint8_t pitch, std::uint32_t step,
                                             std::uint8_t velocity);

// The accent of the notes of this row starting in `step`.
[[nodiscard]] ClipContents set_step_accent(ClipContents contents, std::uint8_t pitch, std::uint32_t step,
                                           bool accent);

} // namespace pun::engine
