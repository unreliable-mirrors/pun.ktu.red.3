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

} // namespace pun::test
