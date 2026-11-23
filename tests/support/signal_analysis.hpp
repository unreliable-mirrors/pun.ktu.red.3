#pragma once

// Small analysis helpers for offline-render tests (issue #3): RMS, peak,
// frequency estimate. Test code only.

#include <cmath>
#include <cstddef>
#include <span>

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

} // namespace pun::test
