#pragma once

// A set's state (issue #135, ADR 0166): everything that changes what plays
// or how it sounds, as plain values, for saving and opening sets. The
// engine hands one out (Engine::capture_set) and takes one in
// (Engine::restore_set); platform/ reads and writes it as a .punset file
// (SetFile). No I/O and no JUCE here (ADR 0001).
//
// One section per domain, in the struct and in set.json alike:
//   transport   the tempo and metre (this issue)
// Later issues add theirs next to it (#136 the tracks' sounds, #137 the
// mixer and FX, #138 clips and scenes, #139 the modulators). Each section
// has its defaults (an empty set) and its ranges; clamp_set_state() pulls
// every value into range, as a value from MIDI would be.

#include <cstdint>

namespace pun::engine {

// set.json's "format": the newest this build writes and reads.
inline constexpr int set_format = 1;

// The tempo range a set holds: the top bar's (ADR 0070).
inline constexpr double set_tempo_min_bpm = 20.0;
inline constexpr double set_tempo_max_bpm = 300.0;
// The metre: beats per bar, and the note value of a beat (a power of two).
inline constexpr std::uint32_t set_beats_per_bar_min = 1;
inline constexpr std::uint32_t set_beats_per_bar_max = 16;
inline constexpr std::uint32_t set_beat_unit_min = 1;
inline constexpr std::uint32_t set_beat_unit_max = 16;

struct SetTransport {
    double tempo_bpm = 120.0;
    std::uint32_t beats_per_bar = 4;
    std::uint32_t beat_unit = 4;

    bool operator==(const SetTransport&) const = default;
};

struct SetState {
    SetTransport transport;

    bool operator==(const SetState&) const = default;
};

// Pulls every value into its range (NaN becomes the default; a beat unit
// becomes the power of two at or below it).
void clamp_set_state(SetState& state) noexcept;

} // namespace pun::engine
