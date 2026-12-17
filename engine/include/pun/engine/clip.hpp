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
// A clip's length is a whole number of beats (ADR 0323): a clip keeps its
// beats when the set's meter changes, so a 4-beat clip in 3/4 is 1 1/3
// bars. A new clip is whole bars of the set's meter (clip_beats_for_bars).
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
//   - beats is clamped to 1..max_beats;
//   - velocity is clamped to 1..127, a length below one tick becomes one tick;
//   - notes above pitch 127 or starting at or after the clip's end are
//     dropped; notes running past the end are cut there;
//   - notes are sorted by start, then pitch (playback scans them in order);
//   - notes of the same pitch never overlap: an earlier note is cut short
//     where a later one of the same pitch starts, and of two notes of the
//     same pitch starting on the same tick only the last one given is kept;
//   - rows (pitches added with + ROW) above 127 are dropped; the rest are
//     sorted high to low, each once;
//   - hidden notes (issue #438, below) follow the same note rules among
//     themselves; one that ends at or before the clip's end is dropped, and
//     one that starts inside the clip (a note crossing the end, kept whole)
//     is dropped unless a note of `notes` with its pitch and start still
//     runs to the clip's end (its visible part was not edited away).
//
// Hidden notes (issue #438): making a clip shorter (resized()) doesn't lose
// the notes past its new end. They go into `hidden`, whole, and a note
// crossing the new end is cut there in `notes` and kept whole in `hidden`.
// Making it longer again brings them back. Only `notes` play or show; the
// clip player never sees `hidden`.

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace pun::engine {

using ClipTick = std::uint32_t;
using ClipId = std::uint32_t;

inline constexpr ClipId no_clip = 0; // ids start at 1

inline constexpr ClipTick ticks_per_beat = 960;
// A 4/4 bar. Not the unit of a clip's length any more (ADR 0323): what an
// old set file's or kept clip's "bars" counted, and the step grid's BAR step
// (the app's bars of the set's meter are issue #283).
inline constexpr std::uint32_t clip_beats_per_bar = 4;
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
    static constexpr std::uint32_t max_beats = 256; // 64 bars of 4/4

    std::string name;
    std::uint32_t beats = clip_beats_per_bar; // the length in beats (ADR 0323); 1 bar of 4/4
    StepLength step = StepLength::sixteenth;
    std::vector<ClipNote> notes;
    LaunchQuantize quantize = LaunchQuantize::project; // its launch quantize (issue #33)
    // Rows added by hand (+ ROW, issue #37): shown even with no notes in
    // them, until the row is cleared. High to low. A pitch with notes is a
    // row anyway (used_pitches()); clip_edit.hpp's row_pitches() gives both.
    std::vector<std::uint8_t> rows;
    // The TEXT its notes say on a SPEECH sound (issue #350, ADR 0374). Empty:
    // the sound's default text. Cut to SpeechSettings::max_text_bytes.
    std::string text;
    // Notes past the clip's end, kept whole until it is made longer again
    // (issue #438): sorted as `notes`. Never played or shown.
    std::vector<ClipNote> hidden;

    [[nodiscard]] ClipTick length_ticks() const noexcept { return beats * ticks_per_beat; }
    friend bool operator==(const ClipContents&, const ClipContents&) = default;
};

// A new clip's length (ADR 0323): `bars` whole bars (at least 1) of a meter
// of `beats_per_bar` beats (0: 4), no more than fit in max_beats.
[[nodiscard]] constexpr std::uint32_t clip_beats_for_bars(std::uint32_t bars, std::uint32_t beats_per_bar) noexcept
{
    const std::uint32_t per_bar = beats_per_bar == 0 ? clip_beats_per_bar : beats_per_bar;
    const std::uint32_t most = ClipContents::max_beats / per_bar;
    return (bars < 1 ? 1u : bars > most ? most : bars) * per_bar;
}

// The whole bars of a meter of `beats_per_bar` beats (0: 4) that hold
// `beats`, a part bar rounded up; at least 1.
[[nodiscard]] constexpr std::uint32_t bars_holding(std::uint32_t beats, std::uint32_t beats_per_bar) noexcept
{
    const std::uint32_t per_bar = beats_per_bar == 0 ? clip_beats_per_bar : beats_per_bar;
    const std::uint32_t bars = beats / per_bar + (beats % per_bar != 0 ? 1u : 0u);
    return bars > 0 ? bars : 1u;
}

// Applies the rules in the header comment. Idempotent.
[[nodiscard]] ClipContents normalize(ClipContents contents);

// The clip made `beats` long (clamped to 1..max_beats), normalised (issue
// #438). Longer: the hidden notes up to the new end come back, a note cut
// at the old end gets its whole length back (with the velocity and accent
// it has now). Shorter: the notes past the new end go into `hidden`, a note
// crossing it is cut there and kept whole in `hidden`. Setting `beats` by
// hand instead keeps no hidden notes inside the clip.
[[nodiscard]] ClipContents resized(ClipContents contents, std::uint32_t beats);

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
    [[nodiscard]] std::uint32_t beats() const noexcept { return contents_.beats; }
    [[nodiscard]] StepLength step() const noexcept { return contents_.step; }
    [[nodiscard]] LaunchQuantize quantize() const noexcept { return contents_.quantize; }
    [[nodiscard]] ClipTick length_ticks() const noexcept { return contents_.length_ticks(); }
    // Sorted by start, then pitch; same-pitch notes never overlap.
    [[nodiscard]] std::span<const ClipNote> notes() const noexcept { return contents_.notes; }

    // Audio-thread safe: the index of the first note starting at or after
    // `tick` (notes().size() if none). A binary search, no allocation.
    [[nodiscard]] std::size_t first_note_at_or_after(ClipTick tick) const noexcept;

    // SPEECH (issue #350). Audio-thread safe: the TEXT's speech_text_id (0:
    // none), and which syllable note `i` (of notes()) sings.
    [[nodiscard]] std::uint64_t text_id() const noexcept { return text_id_; }
    [[nodiscard]] std::uint32_t note_syllable(std::size_t i) const noexcept { return syllables_[i]; }
    // BREATH (issue #417). Audio-thread safe: the ticks without a note
    // sounding before note `i` starts (0: none), round the loop: from the
    // latest end of the notes starting before it, or of the loop's notes
    // one pass earlier.
    [[nodiscard]] ClipTick rest_before(std::size_t i) const noexcept { return rests_[i]; }

private:
    ClipId id_;
    std::uint64_t version_;
    ClipContents contents_;
    std::uint64_t text_id_ = 0;
    std::vector<std::uint32_t> syllables_; // one per note
    std::vector<ClipTick> rests_;          // one per note (issue #417)
};

// The syllable each note sings (issue #350, ADR 0374), one per note: the
// first note's 0, the next one's 1, and so on from the clip's start; the voice
// wraps them by the text's length. Notes starting within syllable_chord_ticks
// of a chord's first one sing together. `notes` sorted by start. So it depends
// on the note alone: every pass of a looping clip, every launch and a clip
// joined part-way sing the same words.
inline constexpr ClipTick syllable_chord_ticks = 40; // ~20 ms at 120 BPM; half a 1/32T step
[[nodiscard]] std::vector<std::uint32_t> note_syllables(std::span<const ClipNote> notes);
// Clip::rest_before's, one per note; `notes` sorted by start, `length` the loop's.
[[nodiscard]] std::vector<ClipTick> note_rests(std::span<const ClipNote> notes, ClipTick length);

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
