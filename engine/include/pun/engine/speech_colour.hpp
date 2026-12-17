// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// A sung voice's colour (issue #417, ADR 0433 decision 7), MODE TUNE: BRIGHT
// and BREATH, after sing-lab's variant F (local branch exp-sing).
//
//   BRIGHT  a singer's formant: a peak at 3 kHz (Q 1.2, +6 dB) mixed in by
//           BRIGHT times how far into a vowel the note is: +6 dB there at
//           100 %, +3.5 dB at 50 %. The vowel's weight (SpeechReader::vowel())
//           rises over 20 ms from the vowel's start and falls over 20 ms to
//           its end (a held vowel: no end while it holds), 0 outside, so
//           consonants and hisses are untouched. Worked out every
//           SpeechGrains::control_frames, followed by a one-pole (5 ms; the
//           amount over 30 ms) and ramped over each block: no clicks. One
//           biquad per voice; its coefficients per sample rate (BrightEq,
//           VoicePool::prepare). Amount 0, followed down to 0: the input
//           returned as it is (the sound of before, to the bit).
//   BREATH  a breath before a phrase (SpeechBreath, one per track): noise
//           through a band-pass (1.6 kHz, Q 0.8) and a high-pass (500 Hz),
//           its envelope a quarter sine up over 65 % of its length and a
//           quarter cosine down over the rest. Its RMS at the envelope's
//           top is the speech's vowels' RMS (SpeechAudio::vowel_level()),
//           20 dB down, times BREATH and the note's velocity (about 23 dB
//           under the vowels over its length at 100 %). The noise is seeded
//           by the track and the breath's start time: a render is the same
//           every time. When a breath is drawn: voice_pool.hpp (live) and
//           Engine::play_clips (a clip, ahead of the note).
//
// No allocation, no locks: the audio thread's.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <numbers>

namespace pun::engine {

// A biquad's coefficients (RBJ), normalised.
struct BiquadCoeffs {
    float b0 = 1.0f, b1 = 0.0f, b2 = 0.0f, a1 = 0.0f, a2 = 0.0f;

    static BiquadCoeffs peak(double hz, double q, double db, double rate) noexcept
    {
        const double a = std::pow(10.0, db / 40.0);
        const double w = 2.0 * std::numbers::pi * hz / rate;
        const double al = std::sin(w) / (2.0 * q);
        const double a0 = 1.0 + al / a;
        return make((1.0 + al * a) / a0, -2.0 * std::cos(w) / a0, (1.0 - al * a) / a0, -2.0 * std::cos(w) / a0,
                    (1.0 - al / a) / a0);
    }
    static BiquadCoeffs band(double hz, double q, double rate) noexcept
    {
        const double w = 2.0 * std::numbers::pi * hz / rate;
        const double al = std::sin(w) / (2.0 * q);
        const double a0 = 1.0 + al;
        return make(al / a0, 0.0, -al / a0, -2.0 * std::cos(w) / a0, (1.0 - al) / a0);
    }
    static BiquadCoeffs high(double hz, double q, double rate) noexcept
    {
        const double w = 2.0 * std::numbers::pi * hz / rate;
        const double al = std::sin(w) / (2.0 * q);
        const double cw = std::cos(w);
        const double a0 = 1.0 + al;
        return make((1.0 + cw) / 2.0 / a0, -(1.0 + cw) / a0, (1.0 + cw) / 2.0 / a0, -2.0 * cw / a0, (1.0 - al) / a0);
    }

private:
    static BiquadCoeffs make(double b0, double b1, double b2, double a1, double a2) noexcept
    {
        return {static_cast<float>(b0), static_cast<float>(b1), static_cast<float>(b2), static_cast<float>(a1),
                static_cast<float>(a2)};
    }
};

// A biquad's state (transposed direct form II).
struct BiquadState {
    float z1 = 0.0f;
    float z2 = 0.0f;

    float run(const BiquadCoeffs& c, float x) noexcept
    {
        const float y = c.b0 * x + z1;
        z1 = c.b1 * x - c.a1 * y + z2;
        z2 = c.b2 * x - c.a2 * y;
        return y;
    }
};

// BRIGHT's peak, for the engine's rate.
struct BrightEq {
    static constexpr double hz = 3000.0;
    static constexpr double q = 1.2;
    static constexpr double db = 6.0; // at 100 %
    BiquadCoeffs peak;
    float amount_k = 1.0f; // the amount's one-pole, per control block
    float weight_k = 1.0f; // the vowel's, per control block

    static BrightEq at(double rate, std::uint32_t control_frames) noexcept
    {
        BrightEq e;
        e.peak = BiquadCoeffs::peak(hz, q, db, rate);
        const double block = static_cast<double>(control_frames) / rate;
        e.amount_k = static_cast<float>(1.0 - std::exp(-block / 0.030));
        e.weight_k = static_cast<float>(1.0 - std::exp(-block / 0.005));
        return e;
    }
};

// One note's BRIGHT (part of its SpeechGrains).
class SpeechBright {
public:
    // Every control block, before its frames: BRIGHT (0-1) and the vowel's
    // weight there (0-1); `frames` the block's.
    void aim(const BrightEq& eq, double amount, float vowel, std::uint32_t frames) noexcept
    {
        amount_ = follow(amount_, static_cast<float>(std::clamp(amount, 0.0, 1.0)), eq.amount_k);
        target_ = follow(target_, amount_ * std::clamp(vowel, 0.0f, 1.0f), eq.weight_k);
        step_ = (target_ - mix_) / static_cast<float>(std::max<std::uint32_t>(frames, 1));
        left_ = frames;
    }
    // The next frame through it.
    float run(const BrightEq& eq, float x) noexcept
    {
        if (left_ == 0) {
            mix_ = target_; // the block's end, exactly
        } else {
            mix_ += step_;
            --left_;
        }
        if (mix_ <= 0.0f && target_ <= 0.0f) {
            state_ = BiquadState{}; // off: the next time from rest
            mix_ = 0.0f;
            return x;
        }
        const float y = state_.run(eq.peak, x);
        return x + mix_ * (y - x);
    }

private:
    static float follow(float now, float to, float k) noexcept
    {
        const float next = now + (to - now) * k;
        return std::abs(to - next) < 1.0e-4f ? to : next;
    }

    BiquadState state_;
    float amount_ = 0.0f; // BRIGHT, followed
    float target_ = 0.0f; // amount times the vowel, followed
    float mix_ = 0.0f;
    float step_ = 0.0f;
    std::uint32_t left_ = 0;
};

// BREATH's filters, for the engine's rate, and what makes their noise's RMS 1.
struct BreathFilters {
    BiquadCoeffs band;
    BiquadCoeffs high;
    float norm = 1.0f;

    // Control thread (VoicePool::prepare).
    static BreathFilters at(double rate) noexcept
    {
        BreathFilters f;
        f.band = BiquadCoeffs::band(1600.0, 0.8, rate);
        f.high = BiquadCoeffs::high(500.0, 0.7, rate);
        BiquadState b;
        BiquadState h;
        std::uint32_t noise = 0x2545F491u;
        double sum = 0.0;
        constexpr int warm = 2048;
        constexpr int frames = 16384;
        for (int i = 0; i < warm + frames; ++i) {
            const float y = h.run(f.high, b.run(f.band, white(noise)));
            if (i >= warm) {
                sum += static_cast<double>(y) * y;
            }
        }
        const double rms = std::sqrt(sum / frames);
        f.norm = rms > 0.0 ? static_cast<float>(1.0 / rms) : 1.0f;
        return f;
    }
    // Uniform white noise in [-1, 1) (xorshift32).
    static float white(std::uint32_t& s) noexcept
    {
        s ^= s << 13;
        s ^= s >> 17;
        s ^= s << 5;
        return static_cast<float>(static_cast<std::int32_t>(s)) * (1.0f / 2147483648.0f);
    }
};

// A track's breath (BREATH): one at a time; a new one takes the place of
// one that hasn't finished.
class SpeechBreath {
public:
    static constexpr double rest_seconds = 0.250;    // a note after this long without one: a phrase's first
    static constexpr double before_seconds = 0.020;  // ahead of a note (a clip's), it ends this before it
    static constexpr double longest_seconds = 0.300; // ahead of a note: at most this long,
    static constexpr double room_seconds = 0.050;    //   and leaves this much of the rest before it free
    static constexpr double shortest_seconds = 0.080; // shorter: none
    static constexpr double at_note_seconds = 0.150; // live: from the note on, this long
    static constexpr double under_vowels = 0.1; // -20 dB: its top's RMS, against the vowels', at 100 %
    static constexpr double rise = 0.65;             // of its length

    // `at`: its first frame (engine time; may be ahead); `length` frames;
    // `level` its top's RMS; `seed` its noise's.
    void start(std::int64_t at, std::uint32_t length, float level, std::uint64_t seed) noexcept
    {
        *this = SpeechBreath{};
        if (length == 0 || !(level > 0.0f)) {
            return;
        }
        at_ = at;
        length_ = length;
        level_ = level;
        seed = (seed ^ (seed >> 31)) * 0xBF58476D1CE4E5B9ull;
        noise_ = static_cast<std::uint32_t>(seed ^ (seed >> 32));
        if (noise_ == 0) {
            noise_ = 0x9E3779B9u;
        }
        rise_ = std::max(1.0, rise * length);
        fall_ = std::max(1.0, static_cast<double>(length) - rise_);
    }
    // One not begun yet at `now` doesn't come.
    void cancel_pending(std::int64_t now) noexcept
    {
        if (at_ >= now && played_ == 0) {
            *this = SpeechBreath{};
        }
    }
    void stop() noexcept { *this = SpeechBreath{}; }
    [[nodiscard]] bool active() const noexcept { return length_ > 0; }
    // One sounding, or due, or over less than `within` frames before `now`.
    [[nodiscard]] bool near(std::int64_t now, std::int64_t within) const noexcept
    {
        return length_ > 0 || (ended_ != no_end && now - ended_ < within);
    }

    // Adds the frames from `start` (engine time) on to `left` and `right`.
    // True: it sounded in them.
    bool render(const BreathFilters& f, float* left, float* right, std::uint32_t frames, std::int64_t start) noexcept
    {
        if (length_ == 0 || at_ >= start + frames) {
            return false;
        }
        const auto from = static_cast<std::uint32_t>(std::max<std::int64_t>(at_ + played_ - start, 0));
        const float gain = level_ * f.norm;
        std::uint32_t i = from;
        for (; i < frames && played_ < length_; ++i, ++played_) {
            const double u = static_cast<double>(played_);
            const double env = u < rise_ ? std::sin(0.5 * std::numbers::pi * u / rise_)
                                         : std::cos(0.5 * std::numbers::pi * (u - rise_) / fall_);
            const float y = high_.run(f.high, band_.run(f.band, BreathFilters::white(noise_)));
            const float s = y * gain * static_cast<float>(env);
            left[i] += s;
            right[i] += s;
        }
        if (played_ >= length_) {
            const std::int64_t ended = at_ + length_;
            *this = SpeechBreath{};
            ended_ = ended;
        }
        return i > from;
    }

private:
    static constexpr std::int64_t no_end = std::numeric_limits<std::int64_t>::min();

    BiquadState band_;
    BiquadState high_;
    std::int64_t at_ = 0;
    std::int64_t ended_ = no_end;
    std::uint32_t length_ = 0;
    std::uint32_t played_ = 0;
    float level_ = 0.0f;
    double rise_ = 1.0;
    double fall_ = 1.0;
    std::uint32_t noise_ = 1;
};

} // namespace pun::engine
