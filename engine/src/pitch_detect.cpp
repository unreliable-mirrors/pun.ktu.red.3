// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/engine/pitch_detect.hpp>

#include <algorithm>
#include <bit>
#include <cmath>
#include <complex>
#include <cstddef>
#include <numbers>
#include <vector>

namespace pun::engine {

namespace {

using Complex = std::complex<double>;

// In-place iterative radix-2 FFT; `twiddles` holds exp(-2 pi i k / n) for
// k < n / 2. inverse: conjugate twiddles, no 1/n scaling.
void fft(std::vector<Complex>& a, const std::vector<Complex>& twiddles, bool inverse)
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
                const Complex w = inverse ? std::conj(twiddles[k * step]) : twiddles[k * step];
                const Complex u = a[i + k];
                const Complex v = a[i + k + half] * w;
                a[i + k] = u + v;
                a[i + k + half] = u - v;
            }
        }
    }
}

struct FramePitch {
    double lag = 0.0;     // period in samples; 0: none found
    double clarity = 0.0; // NSDF height at it
};

// MPM peak picking on nsdf[0..size).
FramePitch pick_pitch(const std::vector<double>& nsdf, std::size_t min_lag, double k)
{
    const std::size_t size = nsdf.size();
    // Key maxima: the highest point of each positive region after the first
    // negative-going zero crossing.
    std::size_t tau = 1;
    while (tau < size && nsdf[tau] > 0.0) {
        ++tau;
    }
    std::vector<std::size_t> maxima;
    while (tau < size) {
        while (tau < size && nsdf[tau] <= 0.0) {
            ++tau;
        }
        std::size_t best = tau;
        while (tau < size && nsdf[tau] > 0.0) {
            if (nsdf[tau] > nsdf[best]) {
                best = tau;
            }
            ++tau;
        }
        if (best < size && best >= min_lag && best + 1 < size) {
            maxima.push_back(best);
        }
    }
    if (maxima.empty()) {
        return {};
    }
    double highest = 0.0;
    for (const std::size_t m : maxima) {
        highest = std::max(highest, nsdf[m]);
    }
    for (const std::size_t m : maxima) {
        if (nsdf[m] < k * highest) {
            continue;
        }
        const double a = nsdf[m - 1];
        const double b = nsdf[m];
        const double c = nsdf[m + 1];
        const double denom = a - 2.0 * b + c;
        double delta = 0.0;
        double peak = b;
        if (denom < 0.0) {
            delta = std::clamp(0.5 * (a - c) / denom, -0.5, 0.5);
            peak = b - 0.25 * (a - c) * delta;
        }
        return {static_cast<double>(m) + delta, std::min(peak, 1.0)};
    }
    return {};
}

} // namespace

PitchDetection detect_pitch(const Sample& sound, const PitchDetectSettings& settings)
{
    PitchDetection result;
    const double rate = sound.sample_rate();
    const std::size_t frames = static_cast<std::size_t>(sound.frames());
    if (!(settings.min_hz > 0.0) || !(settings.max_hz > settings.min_hz) || frames == 0) {
        return result;
    }

    // Frame length: three periods of the lowest pitch, a power of two.
    std::size_t max_lag = static_cast<std::size_t>(std::ceil(rate / settings.min_hz));
    std::size_t window = std::bit_ceil(3 * max_lag);
    if (window > frames) {
        window = frames;
    }
    max_lag = std::min(max_lag, window / 2);
    const std::size_t min_lag = std::max<std::size_t>(2, static_cast<std::size_t>(std::floor(rate / settings.max_hz)));
    if (max_lag < min_lag + 2) {
        return result; // too short to hold two periods of anything in range
    }
    const std::size_t fft_size = std::bit_ceil(2 * window); // zero padded: no circular wrap

    // Frame positions, evenly across the sound, overlapping by at most half.
    std::size_t count = 1;
    if (frames > window) {
        count = std::min<std::size_t>(std::max<std::uint32_t>(settings.max_frames, 1),
                                      (frames - window) / (window / 2) + 1);
    }
    const std::size_t span = frames - window;
    std::vector<std::size_t> starts(count);
    for (std::size_t f = 0; f < count; ++f) {
        starts[f] = count > 1 ? span * f / (count - 1) : 0;
    }
    result.frames = static_cast<std::uint32_t>(count);

    // Mono frames and their levels.
    const std::uint32_t channels = sound.channel_count();
    std::vector<std::vector<float>> mono(count, std::vector<float>(window));
    std::vector<double> rms(count, 0.0);
    double loudest = 0.0;
    for (std::size_t f = 0; f < count; ++f) {
        double energy = 0.0;
        for (std::size_t i = 0; i < window; ++i) {
            const std::size_t at = starts[f] + i;
            float v = 0.0f;
            for (std::uint32_t c = 0; c < channels; ++c) {
                v += sound.channel(c)[at];
            }
            v /= static_cast<float>(channels);
            mono[f][i] = v;
            energy += static_cast<double>(v) * v;
        }
        rms[f] = std::sqrt(energy / static_cast<double>(window));
        loudest = std::max(loudest, rms[f]);
    }
    const double level_floor = std::max(std::pow(10.0, settings.silence_dbfs / 20.0), loudest * std::pow(10.0, settings.quiet_db / 20.0));
    std::vector<std::size_t> considered;
    for (std::size_t f = 0; f < count; ++f) {
        if (rms[f] > 0.0 && rms[f] >= level_floor) {
            considered.push_back(f);
        }
    }
    result.considered = static_cast<std::uint32_t>(considered.size());
    if (considered.empty()) {
        return result; // silence
    }

    std::vector<Complex> twiddles(fft_size / 2);
    for (std::size_t k = 0; k < twiddles.size(); ++k) {
        const double angle = -2.0 * std::numbers::pi * static_cast<double>(k) / static_cast<double>(fft_size);
        twiddles[k] = Complex(std::cos(angle), std::sin(angle));
    }

    std::vector<Complex> z(fft_size);
    std::vector<Complex> w(fft_size);
    std::vector<double> nsdf(max_lag + 2);
    std::vector<FramePitch> pitches(considered.size());
    const std::size_t lags = std::min(max_lag + 2, window);

    // NSDF of one frame from its autocorrelation r (real part or imaginary
    // part of `w`, scaled by 1 / fft_size).
    auto frame_nsdf = [&](const std::vector<float>& x, bool imaginary) {
        const double scale = 1.0 / static_cast<double>(fft_size);
        double m = 0.0; // sum of x_j^2 + x_{j+tau}^2 over the overlap
        for (std::size_t i = 0; i < window; ++i) {
            m += 2.0 * static_cast<double>(x[i]) * x[i];
        }
        std::fill(nsdf.begin(), nsdf.end(), 0.0);
        for (std::size_t tau = 0; tau < lags; ++tau) {
            if (tau > 0) {
                const double a = x[tau - 1];
                const double b = x[window - tau];
                m -= a * a + b * b;
            }
            const double r = (imaginary ? w[tau].imag() : w[tau].real()) * scale;
            nsdf[tau] = m > 1e-12 ? 2.0 * r / m : 0.0;
        }
    };

    for (std::size_t p = 0; p < considered.size(); p += 2) {
        const std::vector<float>& x = mono[considered[p]];
        const bool pair = p + 1 < considered.size();
        const std::vector<float>* y = pair ? &mono[considered[p + 1]] : nullptr;
        std::fill(z.begin(), z.end(), Complex{});
        for (std::size_t i = 0; i < window; ++i) {
            z[i] = Complex(x[i], y != nullptr ? (*y)[i] : 0.0f);
        }
        fft(z, twiddles, false);
        // Split the two spectra, take their power, pack them back: the
        // inverse gives both autocorrelations (real and imaginary parts).
        for (std::size_t k = 0; k < fft_size; ++k) {
            const Complex zk = z[k];
            const Complex zn = std::conj(z[(fft_size - k) & (fft_size - 1)]);
            const Complex xk = 0.5 * (zk + zn);
            const Complex yk = Complex(0.0, -0.5) * (zk - zn);
            w[k] = Complex(std::norm(xk), std::norm(yk));
        }
        fft(w, twiddles, true);
        frame_nsdf(x, false);
        pitches[p] = pick_pitch(nsdf, min_lag, settings.peak_threshold);
        if (pair) {
            frame_nsdf(*y, true);
            pitches[p + 1] = pick_pitch(nsdf, min_lag, settings.peak_threshold);
        }
    }

    // The sound's pitch: the voiced frames that agree with their median.
    // Every frame counts with its energy (issue #161): a played note's loud
    // body outweighs its quiet tail and the room noise around it.
    struct Voiced {
        double pitch;
        double clarity;
        double weight;
    };
    double total_weight = 0.0;
    std::vector<Voiced> voiced;
    for (std::size_t p = 0; p < considered.size(); ++p) {
        const double weight = rms[considered[p]] * rms[considered[p]];
        total_weight += weight;
        const FramePitch& fp = pitches[p];
        if (fp.lag > 0.0 && fp.clarity >= settings.voiced_clarity) {
            voiced.push_back({69.0 + 12.0 * std::log2(rate / fp.lag / 440.0), fp.clarity, weight});
        }
    }
    result.voiced = static_cast<std::uint32_t>(voiced.size());
    if (voiced.empty() || !(total_weight > 0.0)) {
        return result;
    }
    // The weighted median: the pitch below which half the voiced energy lies.
    std::vector<Voiced> sorted = voiced;
    std::sort(sorted.begin(), sorted.end(), [](const Voiced& a, const Voiced& b) { return a.pitch < b.pitch; });
    double voiced_weight = 0.0;
    for (const Voiced& v : sorted) {
        voiced_weight += v.weight;
    }
    double median = sorted.back().pitch;
    double below = 0.0;
    for (const Voiced& v : sorted) {
        below += v.weight;
        if (below >= 0.5 * voiced_weight) {
            median = v.pitch;
            break;
        }
    }
    double sum = 0.0;
    double sum_weight = 0.0;
    double clarity = 0.0;
    std::uint32_t agreeing = 0;
    for (const Voiced& v : voiced) {
        if (std::abs(v.pitch - median) <= 0.5) {
            sum += v.pitch * v.weight;
            sum_weight += v.weight;
            clarity += v.clarity * v.weight;
            ++agreeing;
        }
    }
    result.agreeing = agreeing;
    result.pitch = sum_weight > 0.0 ? sum / sum_weight : median;
    result.frequency_hz = 440.0 * std::exp2((result.pitch - 69.0) / 12.0);
    result.confidence = std::min(clarity / total_weight, 1.0);
    const double nearest = std::clamp(std::round(result.pitch), 0.0, 127.0);
    result.known = result.confidence >= settings.min_confidence;
    if (result.known) {
        result.note = static_cast<std::uint8_t>(nearest);
        result.cents = (result.pitch - nearest) * 100.0;
    }
    return result;
}

} // namespace pun::engine
