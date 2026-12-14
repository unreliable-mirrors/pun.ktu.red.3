// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// SpeechBands (issue #352, ADR 0374): the shape of a speech's spectrum over
// time, for ROBOT, off the audio thread. Every 5 ms: the power spectrum of
// 25 ms round it, smoothed over a width of the voice's own pitch there, so
// its harmonics, and the gaps between them, are gone and only the formants
// are left; then summed into the bands.

#include "fft.hpp"

#include <pun/engine/oscillator.hpp>
#include <pun/engine/speech_sound.hpp>

#include <algorithm>
#include <cmath>
#include <complex>
#include <numbers>

namespace pun::engine {

namespace {

constexpr double window_seconds = 0.025;
constexpr double unvoiced_width_hz = 100.0; // the smoothing where there is no pitch
constexpr double edge_seconds = 0.005;      // of a voiced part, as SpeechReader's
// A part without pitch is a hiss if this much of its power is above hiss_hz:
// from none of it said as it is to all of it.
constexpr double hiss_hz = 2500.0;
constexpr double hiss_from = 0.10;
constexpr double hiss_to = 0.35;

double smoothstep(double t) noexcept
{
    t = std::clamp(t, 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
}

// A spectrum's running sum over frequency, and the running sum of that.
struct Sums {
    double df = 1.0;
    std::vector<double> power; // up to (k + 1/2) df
    std::vector<double> twice;

    void make(const std::vector<std::complex<double>>& spectrum, std::size_t bins, double scale)
    {
        power.resize(bins);
        twice.resize(bins);
        double sum = 0.0;
        double sum2 = 0.0;
        for (std::size_t k = 0; k < bins; ++k) {
            const double before = sum;
            sum += std::norm(spectrum[k]) * scale * (k == 0 ? 0.5 : 1.0);
            sum2 += 0.5 * (before + sum) * df * (k == 0 ? 0.5 : 1.0);
            power[k] = sum;
            twice[k] = sum2;
        }
    }
    // The integral of the running sum from 0 to hz; the spectrum mirrored below 0.
    [[nodiscard]] double integral(double hz) const noexcept
    {
        hz = std::abs(hz);
        const double at = hz / df - 0.5;
        if (at <= 0.0) {
            return 0.5 * power[0] * hz * hz / (0.5 * df);
        }
        const auto k = static_cast<std::size_t>(at);
        if (k + 1 >= power.size()) {
            return twice.back() + (at - static_cast<double>(power.size() - 1)) * df * power.back();
        }
        const double t = at - static_cast<double>(k);
        return twice[k] + (power[k] + 0.5 * t * (power[k + 1] - power[k])) * t * df;
    }
    [[nodiscard]] double up_to(double hz) const noexcept
    {
        const double at = std::max(hz / df - 0.5, 0.0);
        const auto k = static_cast<std::size_t>(at);
        return k + 1 >= power.size() ? power.back() : power[k] + (at - static_cast<double>(k)) * (power[k + 1] - power[k]);
    }
};

} // namespace

SpeechBands::SpeechBands(const Sample& audio, const SpeechPitch& pitch)
{
    const double rate = audio.sample_rate();
    const std::int64_t frames = audio.frames();
    if (frames <= 0 || !(rate > 0.0)) {
        return;
    }
    const float* x = audio.channel(0);
    hop_ = rate * hop_seconds;
    rows_ = static_cast<std::int64_t>(std::ceil(static_cast<double>(frames) / hop_)) + 1;
    values_.assign(static_cast<std::size_t>(rows_) * stride, 0.0f);

    const auto half = std::max<std::int64_t>(static_cast<std::int64_t>(std::llround(rate * window_seconds * 0.5)), 8);
    std::vector<double> window(static_cast<std::size_t>(2 * half + 1));
    double energy = 0.0;
    for (std::int64_t i = -half; i <= half; ++i) {
        const double w = 0.5 + 0.5 * std::cos(std::numbers::pi * static_cast<double>(i) / static_cast<double>(half + 1));
        window[static_cast<std::size_t>(i + half)] = w;
        energy += w * w;
    }
    std::size_t size = 64;
    while (size < 2 * window.size()) {
        size *= 2;
    }
    const auto twiddles = detail::fft_twiddles(size);
    std::vector<std::complex<double>> spectrum(size);
    double edges[count + 1];
    for (std::size_t b = 0; b <= count; ++b) {
        edges[b] = hz_of(lowest + width * static_cast<double>(b));
    }
    Sums sums;
    sums.df = rate / static_cast<double>(size);
    const auto voiced = pitch.voiced();
    std::size_t part = 0;
    for (std::int64_t row = 0; row < rows_; ++row) {
        const double at = static_cast<double>(row) * hop_;
        const auto middle = static_cast<std::int64_t>(std::llround(at));
        std::fill(spectrum.begin(), spectrum.end(), std::complex<double>{});
        for (std::int64_t i = std::max(-half, -middle); i <= std::min(half, frames - 1 - middle); ++i) {
            spectrum[static_cast<std::size_t>(i + half)] =
                window[static_cast<std::size_t>(i + half)] * static_cast<double>(x[middle + i]);
        }
        detail::fft(spectrum, twiddles, false);
        sums.make(spectrum, size / 2, 2.0 / (static_cast<double>(size) * energy)); // mean squares
        while (part < voiced.size() && at >= voiced[part].to) {
            ++part;
        }
        double sung = 0.0;
        double smooth = unvoiced_width_hz;
        if (part < voiced.size() && at > voiced[part].from) {
            const SpeechPitch::Voiced& v = voiced[part];
            sung = smoothstep(std::min(at - v.from, v.to - at) / (rate * edge_seconds));
            const auto marks = pitch.marks().subspan(v.first, v.count);
            const auto m = std::lower_bound(marks.begin(), marks.end(), at * pitch.scale(),
                                            [](const SpeechPitch::Mark& a, double p) { return static_cast<double>(a.at) < p; });
            smooth = rate / static_cast<double>(m == marks.end() ? marks.back().period : m->period);
        }
        float* out = values_.data() + static_cast<std::size_t>(row) * stride;
        const double h = 0.5 * smooth;
        double before = sums.integral(edges[0] + h) - sums.integral(edges[0] - h);
        for (std::size_t b = 0; b < count; ++b) {
            const double next = sums.integral(edges[b + 1] + h) - sums.integral(edges[b + 1] - h);
            out[b] = static_cast<float>(std::max(next - before, 0.0) / smooth);
            before = next;
        }
        const double all = sums.power.back();
        const double high = all > 1.0e-12 ? 1.0 - sums.up_to(hiss_hz) / all : 0.0;
        out[count] = static_cast<float>((1.0 - sung) * smoothstep((high - hiss_from) / (hiss_to - hiss_from)));
    }
}

} // namespace pun::engine
