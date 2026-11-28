// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// Pitch detection (ADR 0006, 0024 step 4; issue #12): finds the key note of
// a sound, with a fine tune in cents and a confidence, or "unknown".
//
// Method: the McLeod pitch method (MPM). Frames of the sound (mixed to mono)
// are taken evenly across it; for each, the normalised square difference
// function (NSDF) is computed from the autocorrelation, which comes from an
// FFT (two real frames packed into one complex transform). The pitch of a
// frame is the first NSDF key maximum within `peak_threshold` of the
// highest one, refined by parabolic interpolation; its height is the
// frame's clarity (1 = perfectly periodic). Taking the first such peak, not
// the highest, keeps the right octave on harmonic tones whose fundamental
// is weak.
//
// The sound's pitch: the frames loud enough to count (within `quiet_db` of
// the loudest, above `silence_dbfs`) are "considered"; the clear ones
// (clarity >= voiced_clarity) are "voiced". Each frame counts with its
// energy (RMS squared, issue #161), so a played note's loud body outweighs
// its quiet tail and the room noise before and after it. The weighted
// median voiced pitch is taken, and the voiced frames within half a
// semitone of it agree; the result is their weighted mean pitch.
// Confidence = the agreeing frames' clarity x energy / the considered
// frames' energy: a steady pitched sound scores near 1, noise near 0, a
// sound that changes pitch in between. Below min_confidence, or with no
// considered frame (silence), it is unknown.
//
// Off the audio thread (allocates, computes): the Engine runs it on its key
// analyser's thread (key_analyzer.hpp).

#include <pun/engine/sample.hpp>

#include <cstdint>

namespace pun::engine {

struct PitchDetectSettings {
    double min_hz = 27.5;   // A0; sets the frame length (3 periods) and the longest lag
    double max_hz = 4200.0; // about C8
    std::uint32_t max_frames = 64; // frames analysed across the sound (fewer if it is short)
    double peak_threshold = 0.9;   // MPM k: the first key maximum >= k x the highest
    double voiced_clarity = 0.7;   // a frame's clarity needed to count as pitched (0.8 before issue #161)
    double min_confidence = 0.5;   // below this the root is unknown
    double quiet_db = -30.0;       // frames this far below the loudest are not considered
    double silence_dbfs = -70.0;   // frames below this RMS level are silent
};

struct PitchDetection {
    bool known = false;      // confident enough; else the root is unknown
    std::uint8_t note = 60;  // nearest MIDI note (60 = C3 here) when known
    double cents = 0.0;      // the sound's pitch - note, in cents [-50, 50] (+: sharp)
    double pitch = 0.0;      // fractional MIDI note (69 = 440 Hz); 0 if nothing was voiced
    double frequency_hz = 0.0;
    double confidence = 0.0; // 0..1
    std::uint32_t frames = 0;     // frames taken
    std::uint32_t considered = 0; // of those, loud enough
    std::uint32_t voiced = 0;     // of those, clear enough
    std::uint32_t agreeing = 0;   // of those, within half a semitone of the median
};

// Not the audio thread. Detects the pitch of `sound` at its own sample
// rate (as it plays at its root key).
[[nodiscard]] PitchDetection detect_pitch(const Sample& sound, const PitchDetectSettings& settings = {});

} // namespace pun::engine
