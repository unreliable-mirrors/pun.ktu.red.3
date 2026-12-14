// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// HUM (ADR 0375, issue #355): a sung or hummed melody into a clip, in two
// steps:
//
//   1. find_hum_notes(): the recording -> HumTake, the notes as they were
//      sung (seconds, fractional pitch, level). The slow part: it tracks the
//      pitch. Needs no tempo and no settings.
//   2. hum_clip(): HumTake + HumClipSettings -> ClipContents, the notes on
//      the clip's grid and scale. Takes microseconds, so a preview calls it
//      again for every change of SCALE, ROOT, OCT, STRENGTH, the step or the
//      tempo, on the same HumTake.
//
// How the notes are found (constants in hum_to_clip.cpp):
//   - the channels' mean, low-passed and brought down to about 16 kHz,
//     rumble below 50 Hz removed;
//   - every 5 ms the YIN difference function over 32 ms (cumulative mean
//     normalised), 57-1150 Hz: its dips are the frame's pitch candidates,
//     refined by parabolic interpolation. A path through all frames picks
//     one candidate or "unvoiced" for each: deep dips and short periods are
//     cheap, jumps cost a little. That path is the octave-error protection
//     (a half or double period has to win over many frames, not in one);
//   - a voiced stretch is split where the level dips by 6 dB and comes back
//     within 100 ms (a note repeated on the same pitch), then fitted with
//     constant pitches, each new one at a price: vibrato isn't worth it, a
//     semitone held for a 1/16 is. Slides and blips between two notes go
//     to the notes, divided where the pitch passes halfway; notes closer
//     than half a semitone are one note;
//   - a note shorter than 60 ms, or 30 dB below the loudest, is dropped.
//
// Not the audio thread: both allocate, and find_hum_notes() takes about
// a hundredth of the recording's length (8 bars at 120: 75 ms or so). A UI
// worker thread runs it.

#include <pun/engine/clip.hpp>
#include <pun/engine/sample.hpp>

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace pun::engine {

// One note as it was sung, before any snapping.
struct HumNote {
    double start = 0.0;    // seconds from the start of the audio given
    double end = 0.0;      // > start; notes never overlap
    double pitch = 60.0;   // fractional MIDI note (69 = 440 Hz), as sung
    double level_db = 0.0; // its RMS level, dBFS
    bool legato = false;   // starts where the previous note ends, by a pitch move alone (no new attack)
    friend bool operator==(const HumNote&, const HumNote&) = default;
};

struct HumTake {
    std::vector<HumNote> notes; // by start; empty: nothing sung was found
    // How far the singer is off concert pitch across the whole take, cents
    // (-50, 50], + sharp. 0 unless there are enough notes that agree on it.
    double tuning_cents = 0.0;
};

// `channels`: 1 or 2 arrays of equal length (more are mixed the same way)
// at `sample_rate`. Nothing usable (no frames, a rate of 8 kHz or less)
// gives an empty take. For a sound that plays at a tape-style speed,
// sample_rate x speed gives the notes as they are heard.
[[nodiscard]] HumTake find_hum_notes(std::span<const std::span<const float>> channels, double sample_rate);

// The same over [start, end) of a Sample (clamped to it); the notes' times
// count from `start`.
[[nodiscard]] HumTake find_hum_notes(const Sample& sound, std::int64_t start, std::int64_t end);

enum class HumScale : std::uint8_t {
    off, // every semitone
    major,
    minor, // natural
    pentatonic_major,
    pentatonic_minor,
    dorian,
    mixolydian,
};

inline constexpr std::size_t hum_scale_count = 7;

// "OFF", "MAJOR", "MINOR", "PENTA MAJOR", "PENTA MINOR", "DORIAN", "MIXOLYDIAN"
[[nodiscard]] const char* hum_scale_name(HumScale scale) noexcept;

// Whether a MIDI note (any octave) is in the scale on `root` (0 = C .. 11 = B).
[[nodiscard]] bool in_hum_scale(HumScale scale, std::uint32_t root, int note) noexcept;

struct HumClipSettings {
    // Where and how long.
    double tempo_bpm = 120.0;
    std::uint32_t beats_per_bar = clip_beats_per_bar; // the set's meter (0: 4)
    double bar_one_seconds = 0.0; // where bar 1 falls in the audio; negative: before its start
    std::uint32_t bars = 0;       // the clip's length; 0: the whole bars that hold the notes
    StepLength step = StepLength::sixteenth;
    // What the user turns.
    HumScale scale = HumScale::off;
    std::uint32_t root = 0; // 0 = C .. 11 = B
    int octaves = 0;        // OCT, after the scale; a note it would put outside 0..127 stays an octave inside
    double strength = 1.0;  // STRENGTH 0..1 (clamped): 1 on the grid, 0 as sung
    // Take HumTake::tuning_cents out before finding the semitone.
    bool correct_tuning = true;
};

// The clip: one voice, no overlaps, all notes inside it, normalized, no
// name (the caller's). No notes found, or a tempo that isn't above 0: a clip
// of the right length with no notes.
//   - Pitch: the nearest semitone; with a SCALE the scale's nearest note.
//     A legato note that comes out on the same pitch as the one before,
//     sung less than 3/4 of a semitone away, is joined to it.
//   - Starts and ends move towards their nearest step line by STRENGTH. A
//     note keeps at least one step at 100 %. Two notes on one step: the
//     second goes to the next step if it lasts beyond it, else the longer
//     of the two stays. (StepLength::bar snaps to the meter's bars.)
//   - A note across the clip's start or end is cut there, or left out if
//     less than half a step of it is inside.
//   - Velocity: 112 for the loudest note, 3 less for each dB below it, not
//     below 40.
[[nodiscard]] ClipContents hum_clip(const HumTake& take, const HumClipSettings& settings);

} // namespace pun::engine
