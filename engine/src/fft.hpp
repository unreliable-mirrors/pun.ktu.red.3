// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The small FFT the offline detectors share (pitch_detect.cpp,
// slice_detect.cpp, hum_to_clip.cpp). Private to the engine's sources. Not
// for the audio thread's inner loops: plain radix-2, double precision.

#include <complex>
#include <cstddef>
#include <numbers>
#include <utility>
#include <vector>

namespace pun::engine::detail {

// exp(-2 pi i k / n) for k < n / 2; n a power of two.
[[nodiscard]] inline std::vector<std::complex<double>> fft_twiddles(std::size_t n)
{
    std::vector<std::complex<double>> twiddles(n / 2);
    for (std::size_t k = 0; k < twiddles.size(); ++k) {
        twiddles[k] = std::polar(1.0, -2.0 * std::numbers::pi * static_cast<double>(k) / static_cast<double>(n));
    }
    return twiddles;
}

// In-place iterative radix-2 FFT of a.size() (a power of two) points, with
// fft_twiddles(a.size()). inverse: conjugate twiddles, no 1/n scaling.
inline void fft(std::vector<std::complex<double>>& a, const std::vector<std::complex<double>>& twiddles, bool inverse)
{
    const std::size_t n = a.size();
    for (std::size_t i = 1, j = 0; i < n; ++i) {
        std::size_t bit = n >> 1;
        for (; (j & bit) != 0; bit >>= 1) {
            j ^= bit;
        }
        j ^= bit;
        if (i < j) {
            std::swap(a[i], a[j]);
        }
    }
    for (std::size_t len = 2; len <= n; len <<= 1) {
        const std::size_t half = len / 2;
        const std::size_t step = n / len;
        for (std::size_t i = 0; i < n; i += len) {
            for (std::size_t k = 0; k < half; ++k) {
                const std::complex<double> w = inverse ? std::conj(twiddles[k * step]) : twiddles[k * step];
                const std::complex<double> u = a[i + k];
                const std::complex<double> v = a[i + k + half] * w;
                a[i + k] = u + v;
                a[i + k + half] = u - v;
            }
        }
    }
}

} // namespace pun::engine::detail
