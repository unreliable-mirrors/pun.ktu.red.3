// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// SPEECH's MODE ROBOT (issue #352, ADR 0374): a channel vocoder. One note's
// carrier goes through a bank of band filters, and the bands come out as loud
// as the speech is there now. The carrier (a saw at the note's pitch, or the
// track's other sound) is the voice pool's; the speech's bands are SpeechBands,
// found off the audio thread, so nothing lags or pumps and no filter is spent
// on the speech.
//
//   bank     32 bands, an ERB each, 80 Hz to 10 kHz; two band passes in
//            series each, neighbours with opposite signs, so that they add up
//            where they meet. Always all 32: BANDS changes what they are told.
//   BANDS    into how many the speech's spectrum is split: the power of each
//            is spread evenly over its width. Any number, also between two
//            whole ones, so it can glide.
//   SHIFT    the speech's spectrum is read that much lower or higher.
//   carrier  evened out first: its own spectrum, measured over 30 ms and
//            smoothed over a few bands, is taken off, so a dull or a bright one
//            carries the words as well. Not the gaps between its harmonics:
//            those stay. One that has faded more than 40 dB fades.
//   level    the speech's, whichever of its formants the carrier's harmonics
//            fall on: what they miss is made up for (6 dB down to 12 dB up).
//   hisses   where the speech has no pitch and is mostly high (s, t, f), it
//            is said as it is instead of vocoded (SpeechBands' hiss).
//   BLEND    from the vocoder (0) to the plain voice (1), at equal power.
//
// All of it is worked out every control_frames frames from the note's start,
// and moves in straight lines between; BANDS, SHIFT and BLEND glide over
// 10 ms. The cost per frame is the bank's, whatever the settings. No
// allocation; a Vocoder is about 1 kB.

#include <pun/engine/speech_sound.hpp>
#include <pun/engine/speech_voice.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>

namespace pun::engine {

// The bank's filters at one sample rate, shared by every note.
struct VocoderBank {
    static constexpr std::size_t count = 32;
    static constexpr double lowest_hz = 80.0;
    static constexpr double highest_hz = 10000.0;
    static constexpr float spread = 0.6f; // the carrier's spectrum is smoothed by this per band

    // A band pass (trapezoidal state variable, as VoiceFilter): from its
    // states s, t, for x:
    //   d = (x - back s - t) in,  y = s + d,  s' = y + d,  t' = t + up y,
    // y 1 / k of unity at the middle of the band.
    alignas(32) float back[count] = {};
    alignas(32) float in[count] = {};
    alignas(32) float up[count] = {};
    float k2[count] = {}; // the two in series to unity
    float tilt[count] = {};   // a band's power to its density, times f^2
    float norm[count] = {};   // of the smoothing
    double low = 0.0;         // the edges, on SpeechBands' scale
    double high = 0.0;
    double hz[count + 1] = {};
    float glide = 1.0f;   // per control: 10 ms
    float slower = 1.0f;  // 30 ms, the carrier's level
    float faster = 1.0f;  // 10 ms, as it rises

    static VocoderBank make(double rate) noexcept;
};

class Vocoder {
public:
    static constexpr std::uint32_t control_frames = 32;

    // At frame 0 and every control_frames frames after it, before the frame.
    void control(const VocoderBank& bank, const SpeechReader& speech, double step, const SpeechControls& c) noexcept;
    // The plain speech is needed until the next control().
    [[nodiscard]] bool wants_plain() const noexcept { return plain_ > 0.0f || plain_step_ > 0.0f; }
    // The next frames, at most up to the next control(): out = the `carrier`
    // vocoded x `fade` + the speech as it is, `plain`, each at its share.
    void process(const VocoderBank& bank, const float* carrier, const float* fade, const float* plain, float* out,
                 std::uint32_t frames) noexcept;

private:
    void map(const VocoderBank& bank) noexcept;

    static constexpr std::size_t n_ = VocoderBank::count;
    alignas(32) float s1_[n_] = {}; // the two band passes' states
    alignas(32) float t1_[n_] = {};
    alignas(32) float s2_[n_] = {};
    alignas(32) float t2_[n_] = {};
    alignas(32) float gain_[n_] = {}; // with the band's sign and k2
    alignas(32) float gain_step_[n_] = {};
    alignas(32) float heard_[n_] = {}; // the carrier's bands, squares summed since the last control
    float level_[n_] = {};             // and their mean square
    float loudest_ = 0.0f;
    float tone_ = 0.0f;
    float tone_step_ = 0.0f;
    float plain_ = 0.0f;
    float plain_step_ = 0.0f;
    std::uint32_t measured_ = 0; // controls since the carrier began
    bool started_ = false;
    // The settings as they glide, and what map() made of BANDS and SHIFT.
    double bands_ = 0.0;
    double shift_ = 0.0;
    double blend_ = 0.0;
    double mapped_bands_ = -1.0;
    double mapped_shift_ = 0.0;
    float edge_at_[n_ + 1] = {};        // a channel's edge, as a place in SpeechBands
    std::uint8_t channel_[n_ + 1] = {}; // the channel a band's edge lies in
    float way_[n_ + 1] = {};            // and how far into it
};

} // namespace pun::engine
