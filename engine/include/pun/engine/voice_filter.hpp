// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The basic per-voice filter (ADR 0025; issue #24; as built: ADR 0057): LP,
// HP or BP with Cutoff, Reso and an Env amount. Real-time safe, no
// allocation.
//
// Topology: a 2-pole state-variable filter, trapezoidal-integrated (TPT,
// Zavalishin / Simper), which stays stable while its coefficients move every
// frame. It gives the low, band and high outputs at once, with
//   input = low + k * band + high
// exactly, for any state. The output is a mix of the three:
//   LP (1, 0, 0), BP (0, 1, 0) (k * band: 0 dB at the centre), HP (0, 0, 1),
//   off (1, 1, 1): the input itself.
// A type change glides these weights, so it does not click.
//
// Parameters (FilterSettings):
// - cutoff in Hz, 20 Hz to 20 kHz (and below 0.49 x the sample rate);
//   g = tan(pi * cutoff / rate);
// - reso 0-1: Q = 0.7071 (Butterworth) at 0 to 25 at 1, exponential in
//   between (k = 1 / Q);
// - env in octaves, -10..+10, bipolar: the cutoff heard is
//     cutoff * 2^(env * level * (1 - vel * (1 - velocity)))
//   clamped to the cutoff range. `level` is the note's filter envelope
//   (ADR 0174): an ADSR of its own (envelope, with the amp envelope's ranges
//   and curves, amp_envelope.hpp), run per note by the voice pool from the
//   note on and released at the note off, 0-1. `vel` (env_velocity, 0-1,
//   default 0) scales the sweep by the note's velocity; at 0 every note
//   sweeps the full Env. Before ADR 0174 the filter followed the amp
//   envelope: a set from then opens with the amp ADSR copied in (vel 0), so
//   it sounds as it did.
//
// Smoothing (no zipper, ready for modulation, ADR 0011, 0014): the cutoff
// (in octaves), the reso and the type's weights glide to their settings
// through a one-pole with a 5 ms time constant, stepped once per chunk of
// `chunk` frames counted from the note on. The envelope is read at the start
// of each chunk. Between chunk starts, g, k and the weights move linearly
// frame by frame, so the coefficients never step. A chunk's coefficients are
// computed when it starts, so a render gives the same output however it is
// split into blocks. The envelope reaches the cutoff one chunk late (0.67 ms
// at 48 kHz).
//
// When a note ends (its envelope or a steal's fade reaches 0), the filter's
// own ringing is not cut: it runs on with no input for ~1 ms, fading
// linearly to 0 (begin_tail, tail).
//
// Cutoff KEY (issue #440, ADR 0462): with `key` on, the cutoff follows the
// note: the frequency of the note's sounding pitch (the voice pool's
// note_pitch, log2 Hz: the key after MIDI FX and transpose, its GLIDE slide
// and its VARI, which carries a pitch bend, and the pitch envelope; not B
// Offset) shifted by `key_offset` semitones (-48..+48), clamped to the
// cutoff range. Env sweeps from it as in HZ. The pool reads the pitch at
// each chunk start, and the cutoff glides to it through the same one-pole,
// so a slide or a bend moves it without a step. `cutoff_hz` is kept for HZ
// (both are saved, so a toggle returns to each).

#include <pun/engine/amp_envelope.hpp>

#include <cmath>
#include <cstdint>
#include <numbers>

namespace pun::engine {

enum class FilterType : std::uint8_t {
    off, // no filtering (the default): voices render exactly as without a filter
    low_pass,
    high_pass,
    band_pass,
};

struct FilterSettings {
    static constexpr double min_cutoff_hz = 20.0;
    static constexpr double max_cutoff_hz = 20000.0;
    static constexpr double max_env_octaves = 10.0;
    static constexpr double max_key_offset = 48.0; // semitones (ADR 0462)

    FilterType type = FilterType::off;
    double cutoff_hz = max_cutoff_hz; // clamped to min..max
    bool key = false;                 // ADR 0462: the cutoff follows the note (KEY); off: HZ
    double key_offset = 0.0;          // KEY: semitones from the note, -48..+48
    float resonance = 0.0f;           // 0-1
    double env_octaves = 0.0;         // -10..+10: octaves at full filter envelope level
    // The filter envelope (ADR 0174): A 1 ms, D 500 ms, S 0, R 300 ms for a
    // new sound.
    static constexpr AmpEnvelopeSettings default_envelope{0.001, 0.5, 0.0f, 0.3};
    AmpEnvelopeSettings envelope = default_envelope;
    float env_velocity = 0.0f; // VEL, 0-1: how much velocity scales the sweep

    friend bool operator==(const FilterSettings&, const FilterSettings&) noexcept = default;
};

// The sweep's velocity scale (ADR 0174): 1 - vel * (1 - velocity), both 0-1.
[[nodiscard]] inline float filter_velocity_scale(float vel, float velocity) noexcept
{
    const float v = vel > 0.0f ? (vel < 1.0f ? vel : 1.0f) : 0.0f; // NaN: 0
    const float n = velocity > 0.0f ? (velocity < 1.0f ? velocity : 1.0f) : 0.0f;
    return 1.0f - v * (1.0f - n);
}

// The settings as the voices run them at one sample rate.
struct FilterTargets {
    bool on = false;      // a type other than off
    double pitch = 0.0;   // log2 of the cutoff in Hz
    bool key = false;     // ADR 0462: the cutoff is the note's pitch + key_offset
    double key_offset = 0.0; // octaves, -4..+4
    double min_pitch = 0.0;
    double max_pitch = 0.0;
    double env = 0.0;     // octaves
    double reso = 0.0;    // 0-1
    double weights[3] = {1.0, 1.0, 1.0}; // low, k * band, high
    double glide = 1.0;   // the one-pole's coefficient per chunk (5 ms)
    double pi_over_rate = 0.0;
    AmpEnvelopeTimes envelope = AmpEnvelope::times(FilterSettings::default_envelope, 48000.0); // ADR 0174
    float env_velocity = 0.0f; // VEL, 0-1

    friend bool operator==(const FilterTargets&, const FilterTargets&) noexcept = default;
};

class VoiceFilter {
public:
    static constexpr std::uint32_t chunk = 32;
    static constexpr double glide_seconds = 0.005;
    static constexpr double max_q = 25.0;
    static constexpr double butterworth_k = std::numbers::sqrt2; // Q 0.7071

    // k for a reso of 0-1 (Q = 1 / k).
    [[nodiscard]] static double k_of(double reso) noexcept
    {
        return butterworth_k * std::pow(1.0 / (max_q * butterworth_k), reso);
    }

    // The pitch targets() gives a cutoff, under `max_pitch` (issue #119: a
    // modulated cutoff alone moves only this).
    [[nodiscard]] static double cutoff_pitch(double cutoff_hz, double max_pitch) noexcept
    {
        const double cutoff = cutoff_hz > FilterSettings::min_cutoff_hz ? cutoff_hz : FilterSettings::min_cutoff_hz;
        const double pitch = std::log2(cutoff);
        return pitch < max_pitch ? pitch : max_pitch;
    }
    // KEY's offset in semitones as targets() keeps it: octaves, clamped to
    // +-48 semitones (NaN: 0). Issue #440: a modulated offset alone moves only this.
    [[nodiscard]] static double key_octaves(double semitones) noexcept
    {
        constexpr double m = FilterSettings::max_key_offset;
        const double st = semitones == semitones ? (semitones < -m ? -m : semitones > m ? m : semitones) : 0.0;
        return st / 12.0;
    }
    // The sounding pitch of MIDI note `semitones` (fractional), log2 Hz.
    [[nodiscard]] static double note_pitch(double semitones) noexcept
    {
        return std::log2(440.0) + (semitones - 69.0) / 12.0;
    }
    // The cutoff the filter glides to, log2 Hz: HZ's, or KEY's from the
    // note's pitch `note` (log2 Hz), within the range.
    [[nodiscard]] static double target_pitch(const FilterTargets& t, double note) noexcept
    {
        if (!t.key) {
            return t.pitch;
        }
        const double p = note + t.key_offset;
        return p == p ? (p < t.min_pitch ? t.min_pitch : p > t.max_pitch ? t.max_pitch : p) : t.max_pitch;
    }
    [[nodiscard]] static FilterTargets targets(const FilterSettings& s, double sample_rate) noexcept
    {
        FilterTargets t;
        t.on = s.type != FilterType::off;
        const double rate = sample_rate > 0.0 ? sample_rate : 48000.0;
        t.min_pitch = std::log2(FilterSettings::min_cutoff_hz);
        const double top = 0.49 * rate < FilterSettings::max_cutoff_hz ? 0.49 * rate : FilterSettings::max_cutoff_hz;
        t.max_pitch = std::log2(top);
        t.pitch = cutoff_pitch(s.cutoff_hz, t.max_pitch);
        t.key = s.key;
        t.key_offset = key_octaves(s.key_offset);
        const double env = s.env_octaves == s.env_octaves ? s.env_octaves : 0.0; // NaN: 0
        t.env = env < -FilterSettings::max_env_octaves  ? -FilterSettings::max_env_octaves
                : env > FilterSettings::max_env_octaves ? FilterSettings::max_env_octaves
                                                        : env;
        t.reso = s.resonance > 0.0f ? (s.resonance < 1.0f ? s.resonance : 1.0f) : 0.0f;
        switch (s.type) {
        case FilterType::off: t.weights[0] = t.weights[1] = t.weights[2] = 1.0; break;
        case FilterType::low_pass: t.weights[0] = 1.0; t.weights[1] = 0.0; t.weights[2] = 0.0; break;
        case FilterType::band_pass: t.weights[0] = 0.0; t.weights[1] = 1.0; t.weights[2] = 0.0; break;
        case FilterType::high_pass: t.weights[0] = 0.0; t.weights[1] = 0.0; t.weights[2] = 1.0; break;
        }
        t.glide = 1.0 - std::exp(-static_cast<double>(chunk) / (glide_seconds * rate));
        t.pi_over_rate = std::numbers::pi / rate;
        t.envelope = AmpEnvelope::times(s.envelope, rate);
        t.env_velocity = s.env_velocity > 0.0f ? (s.env_velocity < 1.0f ? s.env_velocity : 1.0f) : 0.0f;
        return t;
    }

    // A note on: from silence, at the settings (no glide), with the envelope
    // at `level`. Inactive if the filter is off.
    void start(const FilterTargets& t, float level, double note = 0.0) noexcept
    {
        clear_state();
        tail_left_ = 0;
        active_ = t.on;
        pitch_ = target_pitch(t, note);
        reso_ = t.reso;
        for (int i = 0; i < 3; ++i) {
            w_[i] = t.weights[i];
            w_at_[i] = t.weights[i];
            wn_[i] = t.weights[i];
            dw_[i] = 0.0;
        }
        g_ = g_at_ = g_for(t, level);
        k_ = k_at_ = k_of(reso_);
        dg_ = dk_ = 0.0;
        left_ = 0;
    }

    // The filter is turned on under a sounding note: from silence, with the
    // weights at off (the input), gliding to the type's.
    void wake(const FilterTargets& t, float level, double note = 0.0) noexcept
    {
        start(t, level, note);
        for (int i = 0; i < 3; ++i) {
            w_[i] = w_at_[i] = wn_[i] = 1.0;
        }
    }

    void reset() noexcept
    {
        clear_state();
        active_ = false;
        left_ = 0;
        tail_left_ = 0;
    }

    // True while the voice must run through the filter: on, or turned off
    // and still gliding to the input.
    [[nodiscard]] bool active() const noexcept { return active_; }
    // Frames left in the current chunk (0: begin_chunk first).
    [[nodiscard]] std::uint32_t left() const noexcept { return left_; }
    // The cutoff the current chunk is heading to, in Hz.
    [[nodiscard]] double cutoff_hz() const noexcept { return std::atan(g_at_) / pi_over_rate_; }
    [[nodiscard]] double resonance_k() const noexcept { return k_at_; }

    // Starts the next chunk: glides the settings one step, reads the
    // envelope's `level`, and sets the coefficients to move linearly to
    // theirs over the chunk. Turns the filter off (inactive) once it was
    // set off and its weights reached the input's.
    void begin_chunk(const FilterTargets& t, float level, double note = 0.0) noexcept
    {
        pitch_ = glide(pitch_, target_pitch(t, note), t.glide, 1e-6);
        reso_ = glide(reso_, t.reso, t.glide, 1e-6);
        bool bypass = true;
        for (int i = 0; i < 3; ++i) {
            w_[i] = glide(w_[i], t.weights[i], t.glide, 1e-4);
            bypass = bypass && w_[i] == 1.0;
        }
        if (!t.on && bypass) {
            reset();
            return;
        }
        constexpr double inv = 1.0 / static_cast<double>(chunk);
        const double g = g_for(t, level);
        const double k = k_of(reso_);
        g_ = g_at_;
        k_ = k_at_;
        dg_ = (g - g_) * inv;
        dk_ = (k - k_) * inv;
        g_at_ = g;
        k_at_ = k;
        for (int i = 0; i < 3; ++i) {
            dw_[i] = (w_[i] - w_at_[i]) * inv;
            wn_[i] = w_at_[i];
            w_at_[i] = w_[i];
        }
        left_ = chunk;
        // Flush a decayed state to 0 (no denormals in long silences).
        for (int c = 0; c < 2; ++c) {
            if (std::fabs(ic1_[c]) < 1e-20 && std::fabs(ic2_[c]) < 1e-20) {
                ic1_[c] = ic2_[c] = 0.0;
            }
        }
    }

    // Filters `frames` frames (at most left()) in place. Mono: left only.
    template <bool Stereo>
    void process(float* left, float* right, std::uint32_t frames) noexcept
    {
        double g = g_;
        double k = k_;
        double wl = wn_[0];
        double wb = wn_[1];
        double wh = wn_[2];
        double a1 = ic1_[0];
        double a2 = ic2_[0];
        double b1 = ic1_[1];
        double b2 = ic2_[1];
        for (std::uint32_t i = 0; i < frames; ++i) {
            g += dg_;
            k += dk_;
            wl += dw_[0];
            wb += dw_[1];
            wh += dw_[2];
            const double c1 = 1.0 / (1.0 + g * (g + k));
            const double c2 = g * c1;
            const double c3 = g * c2;
            const double kb = wb * k;
            {
                const double v0 = left[i];
                const double v3 = v0 - a2;
                const double v1 = c1 * a1 + c2 * v3;
                const double v2 = a2 + c2 * a1 + c3 * v3;
                a1 = 2.0 * v1 - a1;
                a2 = 2.0 * v2 - a2;
                left[i] = static_cast<float>(wl * v2 + kb * v1 + wh * (v0 - k * v1 - v2));
            }
            if constexpr (Stereo) {
                const double v0 = right[i];
                const double v3 = v0 - b2;
                const double v1 = c1 * b1 + c2 * v3;
                const double v2 = b2 + c2 * b1 + c3 * v3;
                b1 = 2.0 * v1 - b1;
                b2 = 2.0 * v2 - b2;
                right[i] = static_cast<float>(wl * v2 + kb * v1 + wh * (v0 - k * v1 - v2));
            }
        }
        g_ = g;
        k_ = k;
        wn_[0] = wl;
        wn_[1] = wb;
        wn_[2] = wh;
        ic1_[0] = a1;
        ic2_[0] = a2;
        ic1_[1] = b1;
        ic2_[1] = b2;
        left_ -= frames;
        if (left_ == 0) { // land exactly on the chunk's targets
            g_ = g_at_;
            k_ = k_at_;
            for (int i = 0; i < 3; ++i) {
                wn_[i] = w_at_[i];
            }
        }
    }

    // The note has ended (its last layer is silent): the filter's own
    // ringing goes on with no input for `frames` frames, fading linearly to
    // 0, so it is not cut. Coefficients hold where they are.
    void begin_tail(std::uint32_t frames) noexcept
    {
        if (!active_ || frames == 0) {
            reset();
            return;
        }
        active_ = false;
        tail_left_ = tail_frames_ = frames;
    }
    [[nodiscard]] std::uint32_t tail_left() const noexcept { return tail_left_; }

    // Adds up to tail_left() frames of the tail into left (and right). Mono:
    // the left channel's tail into both.
    template <bool Stereo>
    void tail(float* left, float* right, std::uint32_t frames) noexcept
    {
        frames = frames < tail_left_ ? frames : tail_left_;
        const double c1 = 1.0 / (1.0 + g_ * (g_ + k_));
        const double c2 = g_ * c1;
        const double c3 = g_ * c2;
        const double inv = 1.0 / static_cast<double>(tail_frames_);
        for (std::uint32_t i = 0; i < frames; ++i) {
            const double gain = static_cast<double>(tail_left_ - i - 1) * inv;
            float out[2] = {0.0f, 0.0f};
            for (int c = 0; c < (Stereo ? 2 : 1); ++c) {
                const double v3 = -ic2_[c];
                const double v1 = c1 * ic1_[c] + c2 * v3;
                const double v2 = ic2_[c] + c2 * ic1_[c] + c3 * v3;
                ic1_[c] = 2.0 * v1 - ic1_[c];
                ic2_[c] = 2.0 * v2 - ic2_[c];
                out[c] = static_cast<float>(gain * (wn_[0] * v2 + wn_[1] * k_ * v1 + wn_[2] * (-k_ * v1 - v2)));
            }
            left[i] += out[0];
            right[i] += Stereo ? out[1] : out[0];
        }
        tail_left_ -= frames;
        if (tail_left_ == 0) {
            reset();
        }
    }

private:
    [[nodiscard]] static double glide(double now, double target, double coeff, double snap) noexcept
    {
        const double d = target - now;
        return std::fabs(d) < snap ? target : now + coeff * d;
    }

    [[nodiscard]] double g_for(const FilterTargets& t, float level) noexcept
    {
        pi_over_rate_ = t.pi_over_rate;
        double p = pitch_ + t.env * static_cast<double>(level);
        p = p < t.min_pitch ? t.min_pitch : p > t.max_pitch ? t.max_pitch : p;
        return std::tan(std::exp2(p) * t.pi_over_rate);
    }

    void clear_state() noexcept
    {
        ic1_[0] = ic1_[1] = ic2_[0] = ic2_[1] = 0.0;
    }

    double ic1_[2] = {0.0, 0.0};
    double ic2_[2] = {0.0, 0.0};
    double g_ = 0.0, k_ = butterworth_k; // now (per frame)
    double dg_ = 0.0, dk_ = 0.0;
    double g_at_ = 0.0, k_at_ = butterworth_k; // at the end of the current chunk
    double wn_[3] = {1.0, 1.0, 1.0};   // weights now (per frame)
    double dw_[3] = {0.0, 0.0, 0.0};
    double w_at_[3] = {1.0, 1.0, 1.0}; // weights at the end of the current chunk
    double w_[3] = {1.0, 1.0, 1.0};    // the gliding weights (per chunk)
    double pitch_ = 0.0;               // the gliding cutoff, log2 Hz
    double reso_ = 0.0;                // the gliding reso
    double pi_over_rate_ = std::numbers::pi / 48000.0;
    std::uint32_t left_ = 0;
    std::uint32_t tail_left_ = 0;
    std::uint32_t tail_frames_ = 1;
    bool active_ = false;
};

} // namespace pun::engine
