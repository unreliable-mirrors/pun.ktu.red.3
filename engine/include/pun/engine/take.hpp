// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// STOP keeps the take (issue #14, ADR 0021, 0009).
//
// Every track with a live source keeps the last 30 s of it (ListenBuffer).
// STOP arms; at the end of the current bar the track keeps exactly the last
// N bars (1, 2, 4 or 8; default 4), measured back from that bar line. STOP
// again while armed keeps the take at once, cut at the press.
//
// Who does what:
//   - the audio thread only marks the take's range: the arm state, the bar
//     line's (or the press's) engine sample time, and the bar line N bars
//     before it (from the bar lines it has seen; extrapolated at the grid
//     tempo for bars older than the grid's history). It pushes the mark on a
//     queue and posts take_armed events (arm, countdown, disarm);
//   - the take copier (Engine::copy_takes(), run by the housekeeping thread
//     every period) copies the range out of the ring once it is written,
//     shifted by the device's input latency for input sources (not for the
//     master), pads with silence what the buffer did not hold yet, keeps
//     nothing if it is silent, and otherwise makes it the track's sound.
//
// The buffer holds the take limit (30 s) plus a copy margin (2 s by
// default), so a take of the full 30 s stays readable for the margin after
// its last frame is written.
//
// REC (issue #98, ADR 0121): a press starts a take at its frame, the next
// press stops it at its frame (or the take limit does, 30 s after the
// start); the audio thread only stamps the two frames, and the same copier
// keeps exactly that range. KEEP N BARS is STOP with the length given.
//
// Take length vs. the 30 s: a length that does not fit at the current tempo
// is refused with its reason (check_take_length). A chosen length that no
// longer fits after a tempo change falls back to the longest one that fits
// (fitting_take_bars) and returns when the tempo allows: the choice is kept.

#include <pun/engine/project_snapshot.hpp>
#include <pun/engine/sample.hpp>
#include <pun/engine/sound_shape.hpp>
#include <pun/engine/event.hpp>

#include <array>
#include <cstdint>
#include <memory>
#include <string>

namespace pun::engine {

// The take lengths STOP offers, in bars.
inline constexpr std::array<std::uint32_t, 4> take_lengths{1, 2, 4, 8};
inline constexpr std::uint32_t default_take_bars = 4;

[[nodiscard]] constexpr bool is_take_length(std::uint32_t bars) noexcept
{
    for (const std::uint32_t b : take_lengths) {
        if (b == bars) {
            return true;
        }
    }
    return false;
}

// Whether `bars` bars fit in the buffer at a tempo.
struct TakeLengthCheck {
    std::uint32_t bars = 0;
    bool valid = false;         // one of take_lengths
    bool fits = false;          // valid, and seconds <= limit_seconds
    double seconds = 0.0;       // bars at the tempo
    double limit_seconds = 0.0; // the buffer's take limit (30 s)

    // Why it is refused, e.g. "8 BARS = 32.00 S > 30.00 S BUFFER"; empty if it fits.
    [[nodiscard]] std::string reason() const;
};

// Any thread.
[[nodiscard]] TakeLengthCheck check_take_length(std::uint32_t bars, double tempo_bpm, std::uint32_t beats_per_bar,
                                                double limit_seconds) noexcept;

// Any thread. The longest take length <= `chosen` that fits; 1 if none does
// (the take is then cut to the limit).
[[nodiscard]] std::uint32_t fitting_take_bars(std::uint32_t chosen, double tempo_bpm, std::uint32_t beats_per_bar,
                                              double limit_seconds) noexcept;

// The last take of a track, as the copier made it (Engine::last_take).
struct TakeInfo {
    TakeResult result = TakeResult::nothing_to_keep;
    bool taken = false;           // a take has been copied (or refused) on this track
    std::uint64_t id = 0;         // kept: its KeptTake::id (issue #15); else 0
    bool at_press = false;        // cut at a second press, not at the bar line
    std::uint32_t bars = 0;       // the length kept (after any fallback); 0: a REC take, free length (issue #98)
    std::int64_t start = 0;       // its range in engine sample time, before the latency shift
    std::int64_t end = 0;
    std::int64_t frames = 0;      // end - start
    std::int64_t padded_frames = 0; // silence at the start: the buffer did not hold them
    // The latency shifted by: the input latency, or for a master take the
    // engine's output latency (the limiter, issue #51).
    std::int64_t latency_frames = 0;
    bool latency_known = false;   // the device reported its input latency (else 0 is used)
    double tempo_bpm = 120.0;     // the grid tempo of the bar the take ended in
    std::uint32_t beats_per_bar = 4;
    float peak = 0.0f;            // of the copied audio
    std::shared_ptr<const Sample> sound; // kept: the take (the zone's source)
    SoundShape shape;             // kept: the shape it was published with (SPEED 1x, at the take's tempo)
    SoundSlot into = SoundSlot::a; // the sound it was kept into: A (STOP) or B (STOP INTO B, issue #17)
    // A silent side (issue #294, ADR 0337): each side's peak (right = left
    // for a mono take), and the CHANNELS the kept take was set to: L or R
    // when it is a stereo SOUND IN take whose other side peaks below
    // take_silent_side_peak throughout and this one doesn't (the app shows
    // ONE SIDE SILENT: PLAYING L ON BOTH); else STEREO (both sides silent
    // too). Master takes and imported sounds are not checked.
    float peak_left = 0.0f;
    float peak_right = 0.0f;
    SoundChannels channels = SoundChannels::stereo;
    [[nodiscard]] bool one_side_silent() const noexcept { return channels != SoundChannels::stereo; }
};

// -60 dBFS: a side of a stereo take that never reaches it is silent (issue #294).
inline constexpr float take_silent_side_peak = 0.001f;

// Any thread. The CHANNELS a stereo take with these side peaks plays with:
// the side with the signal when the other is silent, else STEREO.
[[nodiscard]] constexpr SoundChannels take_channels(float peak_left, float peak_right) noexcept
{
    const bool left = peak_left >= take_silent_side_peak;
    const bool right = peak_right >= take_silent_side_peak;
    return left == right ? SoundChannels::stereo : left ? SoundChannels::left : SoundChannels::right;
}


// Any thread. The shape a take is published with (SPEED 1x, ADR 0148):
// the take's exact length at speed 1, so it plays as is and a trim keeps the
// pitch; its tempo and duration in bars are stored with it. Used by the copier, and for a take loaded back from the
// library (RECENT SOUNDS, issue #20).
[[nodiscard]] SoundShape take_shape(std::int64_t frames, double sample_rate, double tempo_bpm,
                                    std::uint32_t beats_per_bar) noexcept;

} // namespace pun::engine
