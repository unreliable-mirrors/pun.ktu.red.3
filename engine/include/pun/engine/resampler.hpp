// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// Resamplers (ADR 0006, 0017; issues #4, #10).
//
// A resampler reads a sample channel at a fractional frame position. The
// voice advances the position by its playback rate (the "increment") once
// per output frame and asks the resampler for the value there; the
// increment is passed along so a band-limited resampler can widen its
// anti-aliasing kernel when reading faster than one frame per frame
// (|increment| > 1: the output rate is lower than the sample's) and so the
// sign (reverse playback, ADR 0010) is known.
//
// Interface (the `Resampler` concept below):
//   - `R::reach`: how many frames before floor(position) and after it the
//     resampler may read; must not exceed Sample::guard_frames.
//   - `r.reset()`: called when a voice starts (for resamplers with state).
//   - `r.read(channel, position, increment)`: the interpolated value;
//     `channel` points at frame 0 of a Sample channel (guard frames around
//     it), `position` is in [-1, frames]. Real-time safe, noexcept.
//
// Voices are templated on the resampler type, so the per-frame call is
// inlined; which resampler a voice uses is chosen per note by
// `ResamplerKind` (voice_pool.cpp dispatches once per voice per block).
//
// Two resamplers:
//   - `LinearResampler`: two-point linear interpolation. Cheap, aliases;
//     kept for tests and as a fallback.
//   - `SincResampler` (issue #10, the default): Kaiser-windowed sinc, 64
//     taps, from a polyphase table of 512 phases (`SincTable`, built off the
//     audio thread and shared read-only). See SincTable for the numbers.
//
// Offline, `resample()` converts a whole buffer by a ratio with the same
// kernel (no reach limit): sample-rate conversion of loaded files, the
// varispeed render of a shaped sound (issue #11).

#include <pun/engine/sample.hpp>

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
#include <emmintrin.h>
#define PUN_RESAMPLER_SSE2 1
#endif

namespace pun::engine {

enum class ResamplerKind : std::uint8_t {
    linear,
    sinc,
};

template <typename R>
concept Resampler = requires(R r, const R cr, const float* channel, double position, double increment) {
    { R::reach } -> std::convertible_to<std::int64_t>;
    { r.reset() } noexcept;
    { cr.read(channel, position, increment) } noexcept -> std::same_as<float>;
} && (R::reach <= Sample::guard_frames);

namespace detail {
// floor() as an integer without the library call; also right for negative
// positions (reverse playback reaches into the leading guard).
[[nodiscard]] inline std::int64_t floor_frame(double position) noexcept
{
    auto i = static_cast<std::int64_t>(position);
    if (position < static_cast<double>(i)) {
        --i;
    }
    return i;
}
} // namespace detail

// Two-point linear interpolation: the Phase 1 placeholder. No
// anti-aliasing; aliases when pitching up and dulls slightly between frames.
class LinearResampler {
public:
    static constexpr std::int64_t reach = 1;

    constexpr void reset() noexcept {}

    [[nodiscard]] float read(const float* channel, double position, double /*increment*/) const noexcept
    {
        const std::int64_t i = detail::floor_frame(position);
        const auto frac = static_cast<float>(position - static_cast<double>(i));
        const float a = channel[i];
        const float b = channel[i + 1];
        return a + (b - a) * frac;
    }

    // Two channels at one position.
    void read_pair(const float* c0, const float* c1, double position, double increment, float& a, float& b) const noexcept
    {
        a = read(c0, position, increment);
        b = read(c1, position, increment);
    }
};

static_assert(Resampler<LinearResampler>);

// The windowed-sinc kernel, tabulated (issue #10). Immutable once built;
// building allocates and computes (0.26 MB, ~33k kernel points), so it is
// done off the audio thread: the voice pool builds one when it is
// constructed, an offline render builds or borrows one.
//
//   h(t) = sinc(t) * kaiser(t / half_taps, beta),  |t| < half_taps
//
// Cutoff at the Nyquist frequency of the slower of the two rates (the
// kernel is stretched by |increment| when reading faster than 1), so a
// fractional read at increment <= 1 is a 64-tap FIR and an integer
// position returns the frame exactly (h(0) = 1, h(n) = 0).
//
// Defaults and their trade-off: 64 taps with beta 9.0 put the transition
// band at roughly 0.91-1.09 x Nyquist with ~90 dB stopband, so the
// passband is flat (measured within 0.0002 dB) to 0.9 x Nyquist and
// aliases and images landing below 0.9 x Nyquist stay under -90 dB
// (measured -99 dB or lower). Halving the taps halves the CPU but doubles
// the transition band (flat only to ~0.8 x Nyquist at the same
// rejection); 512 phases with linear interpolation between neighbouring
// phases keep the table error near -110 dB at 128 KB per layout. Measured
// numbers: resampler_test.cpp, ADR 0031.
class SincTable {
public:
    static constexpr int half_taps = 32;
    static constexpr int taps = 2 * half_taps; // per output frame at |increment| <= 1
    static constexpr int phases = 512;         // per frame; power of two
    static constexpr double kaiser_beta = 9.0;

    // Builds the table (allocates; not on the audio thread).
    SincTable();

    // Phase p (0..phases) of the polyphase layout: taps[k] = h(k - 31 - p / phases)
    // for k = 0..taps-1, the weights of frames floor(position) - 31 + k at
    // fractional position p / phases.
    [[nodiscard]] const float* phase(int p) const noexcept { return polyphase_.data() + static_cast<std::size_t>(p) * taps; }

    // The kernel sampled continuously: kernel()[j] = h(j / phases - half_taps)
    // for j = 0..taps * phases, plus one trailing zero.
    [[nodiscard]] const float* kernel() const noexcept { return kernel_.data(); }

private:
    std::vector<float> polyphase_; // (phases + 1) x taps
    std::vector<float> kernel_;    // taps * phases + 2
};

// Kaiser-windowed sinc resampler over a SincTable (issue #10). Stateless
// apart from the table it points at, which must outlive it.
//
// In a voice, the kernel is widened by up to max_scale (reading at most an
// octave faster than the output rate with full anti-aliasing: that fills
// Sample::guard_frames); faster reads clamp the widening and alias above
// it. At |increment| <= 1 a read costs 2 x 64 multiply-adds (SSE2 where
// available); at an integer position it is a single load, so a sample at
// the engine's rate costs what the linear resampler does. Widened reads
// (1 < |increment| <= 2) are scalar and cost about 64 x |increment| table
// interpolations: convert such files at load time with resample() where
// CPU matters.
class SincResampler {
public:
    static constexpr double max_scale = 2.0;
    static constexpr std::int64_t reach = static_cast<std::int64_t>(SincTable::half_taps * max_scale);

    explicit SincResampler(const SincTable& table) noexcept : table_(&table) {}

    constexpr void reset() noexcept {}

    [[nodiscard]] float read(const float* channel, double position, double increment) const noexcept
    {
        double scale = increment < 0.0 ? -increment : increment;
        if (scale <= 1.0) {
            return read_unscaled(channel, position);
        }
        if (scale > max_scale) {
            scale = max_scale;
        }
        return read_scaled(channel, position, scale);
    }

    // Two channels at one position: exactly read() of each. A widened read
    // works its weights out once for both (issue #296).
    void read_pair(const float* c0, const float* c1, double position, double increment, float& a, float& b) const noexcept
    {
        const double scale = increment < 0.0 ? -increment : increment;
        if (scale <= 1.0) {
            a = read_unscaled(c0, position);
            b = read_unscaled(c1, position);
            return;
        }
        read_scaled_pair(c0, c1, position, scale > max_scale ? max_scale : scale, a, b);
    }
    void read_scaled_pair(const float* c0, const float* c1, double position, double scale, float& a,
                          float& b) const noexcept;

    // The kernel stretched by `scale` (> 1: the cutoff is 1 / scale of the
    // channel's Nyquist frequency). Reads frames within
    // half_taps x scale of `position`, so callers beyond max_scale must
    // provide that much guard themselves (resample() does).
    [[nodiscard]] float read_scaled(const float* channel, double position, double scale) const noexcept;

    // The kernel at its own width (|increment| <= 1).
    [[nodiscard]] float read_unscaled(const float* channel, double position) const noexcept
    {
        const std::int64_t i = detail::floor_frame(position);
        const double frac = position - static_cast<double>(i);
        if (frac == 0.0) {
            return channel[i];
        }
        const double p = frac * SincTable::phases; // in (0, phases)
        const auto ip = static_cast<int>(p);
        const auto f = static_cast<float>(p - ip);
        const float* x = channel + i - (SincTable::half_taps - 1);
        const float* r0 = table_->phase(ip);
        const float* r1 = r0 + SincTable::taps;
#ifdef PUN_RESAMPLER_SSE2
        __m128 a0 = _mm_setzero_ps();
        __m128 a1 = _mm_setzero_ps();
        __m128 b0 = _mm_setzero_ps();
        __m128 b1 = _mm_setzero_ps();
        for (int k = 0; k < SincTable::taps; k += 8) {
            const __m128 x0 = _mm_loadu_ps(x + k);
            const __m128 x1 = _mm_loadu_ps(x + k + 4);
            a0 = _mm_add_ps(a0, _mm_mul_ps(x0, _mm_loadu_ps(r0 + k)));
            a1 = _mm_add_ps(a1, _mm_mul_ps(x1, _mm_loadu_ps(r0 + k + 4)));
            b0 = _mm_add_ps(b0, _mm_mul_ps(x0, _mm_loadu_ps(r1 + k)));
            b1 = _mm_add_ps(b1, _mm_mul_ps(x1, _mm_loadu_ps(r1 + k + 4)));
        }
        // s0 + f (s1 - s0), lane-wise, then the horizontal sum.
        const __m128 a = _mm_add_ps(a0, a1);
        __m128 v = _mm_add_ps(a, _mm_mul_ps(_mm_set1_ps(f), _mm_sub_ps(_mm_add_ps(b0, b1), a)));
        v = _mm_add_ps(v, _mm_movehl_ps(v, v));
        v = _mm_add_ss(v, _mm_shuffle_ps(v, v, 1));
        return _mm_cvtss_f32(v);
#else
        float a[4] = {};
        float b[4] = {};
        for (int k = 0; k < SincTable::taps; k += 4) {
            for (int j = 0; j < 4; ++j) {
                a[j] += x[k + j] * r0[k + j];
                b[j] += x[k + j] * r1[k + j];
            }
        }
        const float s0 = (a[0] + a[1]) + (a[2] + a[3]);
        const float s1 = (b[0] + b[1]) + (b[2] + b[3]);
        return s0 + f * (s1 - s0);
#endif
    }

private:
    const SincTable* table_;
};

static_assert(Resampler<SincResampler>);
static_assert(SincResampler::reach <= Sample::guard_frames);

// Offline (allocates; not on the audio thread). Resamples `input` with the
// sinc kernel, reading `step` input frames per output frame: output frame n
// is the input at position n x step, for every n with n x step < frames,
// i.e. ceil(frames / step) frames. Zero outside the input. Any step > 0:
// the kernel widens with no limit (anti-aliased at any speed).
//   step = from_rate / to_rate    sample-rate conversion (44100 / 48000)
//   step = 2^(semitones / 12)     tape-style varispeed (issue #11)
// Throws std::invalid_argument unless step > 0 (and finite).
[[nodiscard]] std::vector<float> resample(std::span<const float> input, double step, const SincTable& table);

} // namespace pun::engine
