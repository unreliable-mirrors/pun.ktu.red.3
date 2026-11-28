// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// Small analysis helpers for offline-render tests (issue #3): RMS, peak,
// frequency estimate. Test code only.

#include <cmath>
#include <complex>
#include <cstddef>
#include <span>
#include <utility>
#include <vector>

namespace pun::test {

[[nodiscard]] inline double rms(std::span<const float> samples) noexcept
{
    if (samples.empty()) {
        return 0.0;
    }
    double sum = 0.0;
    for (float s : samples) {
        sum += static_cast<double>(s) * static_cast<double>(s);
    }
    return std::sqrt(sum / static_cast<double>(samples.size()));
}

[[nodiscard]] inline double peak(std::span<const float> samples) noexcept
{
    double p = 0.0;
    for (float s : samples) {
        p = std::fmax(p, std::fabs(static_cast<double>(s)));
    }
    return p;
}

[[nodiscard]] inline bool all_zero(std::span<const float> samples) noexcept
{
    for (float s : samples) {
        if (s != 0.0f) {
            return false;
        }
    }
    return true;
}

// Fundamental of a roughly periodic signal from its upward zero crossings
// (linearly interpolated between samples). 0 if fewer than two crossings.
// Good for clean tones; not a pitch detector.
[[nodiscard]] inline double estimate_frequency(std::span<const float> samples, double sample_rate) noexcept
{
    double first = -1.0;
    double last = -1.0;
    std::size_t crossings = 0;
    for (std::size_t i = 1; i < samples.size(); ++i) {
        const double a = samples[i - 1];
        const double b = samples[i];
        if (a < 0.0 && b >= 0.0) {
            const double t = static_cast<double>(i - 1) + (-a / (b - a));
            if (first < 0.0) {
                first = t;
            }
            last = t;
            ++crossings;
        }
    }
    if (crossings < 2) {
        return 0.0;
    }
    return static_cast<double>(crossings - 1) * sample_rate / (last - first);
}

// Magnitude of the Hann-windowed DFT of `samples` at `frequency` Hz
// (any frequency, not only bin centres), normalised so a full-scale sine
// of that frequency gives about 0.5 x its amplitude.
[[nodiscard]] inline double dft_magnitude(std::span<const float> samples, double sample_rate, double frequency) noexcept
{
    const double n = static_cast<double>(samples.size());
    const double w = 2.0 * 3.14159265358979323846 * frequency / sample_rate;
    double re = 0.0;
    double im = 0.0;
    for (std::size_t i = 0; i < samples.size(); ++i) {
        const double t = static_cast<double>(i);
        const double hann = 0.5 - 0.5 * std::cos(2.0 * 3.14159265358979323846 * t / n);
        const double x = hann * static_cast<double>(samples[i]);
        re += x * std::cos(w * t);
        im -= x * std::sin(w * t);
    }
    return std::sqrt(re * re + im * im) / n;
}

// The frequency of the strongest spectral peak between `low` and `high` Hz:
// a scan in 2-cent steps, then a golden-section refinement to ~0.01 cent.
// For tones with artefacts around them (a pitch shifter's output), where
// zero crossings miscount.
[[nodiscard]] inline double peak_frequency(std::span<const float> samples, double sample_rate, double low,
                                           double high) noexcept
{
    double best = low;
    double best_mag = -1.0;
    const double step = std::exp2(2.0 / 1200.0);
    for (double f = low; f <= high; f *= step) {
        const double m = dft_magnitude(samples, sample_rate, f);
        if (m > best_mag) {
            best_mag = m;
            best = f;
        }
    }
    double a = best / step;
    double b = best * step;
    const double g = 0.6180339887498949;
    double c = b - g * (b - a);
    double d = a + g * (b - a);
    double mc = dft_magnitude(samples, sample_rate, c);
    double md = dft_magnitude(samples, sample_rate, d);
    while (b / a > std::exp2(0.01 / 1200.0)) {
        if (mc > md) {
            b = d;
            d = c;
            md = mc;
            c = b - g * (b - a);
            mc = dft_magnitude(samples, sample_rate, c);
        } else {
            a = c;
            c = d;
            mc = md;
            d = a + g * (b - a);
            md = dft_magnitude(samples, sample_rate, d);
        }
    }
    return 0.5 * (a + b);
}


// Amplitude spectrum of `samples` (a power-of-two length N), rectangular
// window, radix-2 FFT: bins 0..N/2, scaled so a sine of amplitude A with a
// whole number b of periods in the buffer (0 < b < N/2) reads A at bin b
// (and nothing elsewhere: no leakage). For resampler measurements, where
// the tones are chosen to land on bins.
[[nodiscard]] inline std::vector<double> amplitude_spectrum(std::span<const float> samples)
{
    const std::size_t n = samples.size();
    std::vector<std::complex<double>> x(samples.begin(), samples.end());
    for (std::size_t i = 1, j = 0; i < n; ++i) {
        std::size_t bit = n >> 1;
        for (; (j & bit) != 0; bit >>= 1) {
            j ^= bit;
        }
        j ^= bit;
        if (i < j) {
            std::swap(x[i], x[j]);
        }
    }
    for (std::size_t len = 2; len <= n; len <<= 1) {
        const double a = -2.0 * 3.14159265358979323846 / static_cast<double>(len);
        for (std::size_t i = 0; i < n; i += len) {
            for (std::size_t k = 0; k < len / 2; ++k) {
                const std::complex<double> w = std::polar(1.0, a * static_cast<double>(k));
                const std::complex<double> u = x[i + k];
                const std::complex<double> v = x[i + k + len / 2] * w;
                x[i + k] = u + v;
                x[i + k + len / 2] = u - v;
            }
        }
    }
    std::vector<double> out(n / 2 + 1);
    for (std::size_t b = 0; b <= n / 2; ++b) {
        const double scale = (b == 0 || b == n / 2) ? 1.0 : 2.0;
        out[b] = scale * std::abs(x[b]) / static_cast<double>(n);
    }
    return out;
}

} // namespace pun::test
