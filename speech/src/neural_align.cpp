// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Two audios of the same words aligned (issue #348, ADR 0412): a NEURAL
// voice's model gives no phoneme times, so the CLASSIC speech of the same
// phonemes, whose times eSpeak NG knows, is aligned to it by dynamic time
// warping over their MFCCs, as forced aligners built on eSpeak NG do.

#include "neural.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <limits>
#include <numbers>

namespace pun::speech::neural {

namespace {

constexpr double hop_seconds = 0.010;
constexpr double window_seconds = 0.025;
constexpr int mel_bands = 26;
constexpr int coefficients = 13; // c0 (the level) to c12
constexpr double lowest_hz = 100.0;
constexpr double highest_hz = 7000.0;
// What a step of one audio alone adds to a path, on top of its distance (the
// distance of two frames of unit-variance coefficients is about 5).
constexpr float step_cost = 2.5f;

void fft(std::vector<std::complex<double>>& a)
{
    const std::size_t n = a.size();
    for (std::size_t i = 1, j = 0; i < n; ++i) {
        std::size_t bit = n >> 1;
        for (; (j & bit) != 0; bit >>= 1)
            j ^= bit;
        j ^= bit;
        if (i < j)
            std::swap(a[i], a[j]);
    }
    for (std::size_t len = 2; len <= n; len <<= 1) {
        const double angle = -2.0 * std::numbers::pi / static_cast<double>(len);
        const std::complex<double> step(std::cos(angle), std::sin(angle));
        for (std::size_t i = 0; i < n; i += len) {
            std::complex<double> w(1.0, 0.0);
            for (std::size_t k = 0; k < len / 2; ++k) {
                const auto u = a[i + k];
                const auto v = a[i + k + len / 2] * w;
                a[i + k] = u + v;
                a[i + k + len / 2] = u - v;
                w *= step;
            }
        }
    }
}

double mel(double hz)
{
    return 2595.0 * std::log10(1.0 + hz / 700.0);
}

// Frames of MFCCs, each coefficient then made zero-mean and unit-variance
// over the audio: what is left is the shape of the sounds, not the voice's
// level or timbre.
std::vector<std::array<float, coefficients>> mfccs(std::span<const float> audio, double rate)
{
    const auto window = static_cast<std::size_t>(std::lround(window_seconds * rate));
    const double hop = hop_seconds * rate;
    std::size_t size = 1;
    while (size < window)
        size <<= 1;
    const std::size_t frames = audio.size() < window ? 1 : 1 + static_cast<std::size_t>(static_cast<double>(audio.size() - window) / hop);

    std::vector<double> hamming(window);
    for (std::size_t i = 0; i < window; ++i)
        hamming[i] = 0.54 - 0.46 * std::cos(2.0 * std::numbers::pi * static_cast<double>(i) / static_cast<double>(window - 1));
    // Triangular mel filters over the bins.
    const double top = std::min(highest_hz, rate * 0.5 * 0.95);
    std::vector<double> edges(mel_bands + 2);
    for (int i = 0; i < mel_bands + 2; ++i) {
        const double m = mel(lowest_hz) + (mel(top) - mel(lowest_hz)) * i / (mel_bands + 1);
        edges[static_cast<std::size_t>(i)] = 700.0 * (std::pow(10.0, m / 2595.0) - 1.0);
    }
    const std::size_t bins = size / 2 + 1;
    std::vector<std::array<double, mel_bands>> weights(bins);
    for (std::size_t b = 0; b < bins; ++b) {
        const double hz = static_cast<double>(b) * rate / static_cast<double>(size);
        for (int m = 0; m < mel_bands; ++m) {
            const double lo = edges[static_cast<std::size_t>(m)];
            const double mid = edges[static_cast<std::size_t>(m) + 1];
            const double hi = edges[static_cast<std::size_t>(m) + 2];
            double w = 0.0;
            if (hz > lo && hz <= mid)
                w = (hz - lo) / (mid - lo);
            else if (hz > mid && hz < hi)
                w = (hi - hz) / (hi - mid);
            weights[b][static_cast<std::size_t>(m)] = w;
        }
    }

    std::vector<std::array<float, coefficients>> out(frames);
    std::vector<std::complex<double>> spectrum(size);
    std::array<double, mel_bands> energy{};
    for (std::size_t f = 0; f < frames; ++f) {
        const auto start = static_cast<std::size_t>(std::lround(static_cast<double>(f) * hop));
        double previous = start > 0 && start - 1 < audio.size() ? audio[start - 1] : 0.0;
        for (std::size_t i = 0; i < size; ++i) {
            double x = 0.0;
            if (i < window && start + i < audio.size()) {
                const double s = audio[start + i];
                x = (s - 0.97 * previous) * hamming[i]; // pre-emphasis
                previous = s;
            }
            spectrum[i] = {x, 0.0};
        }
        fft(spectrum);
        energy.fill(0.0);
        for (std::size_t b = 0; b < bins; ++b) {
            const double power = std::norm(spectrum[b]);
            for (std::size_t m = 0; m < mel_bands; ++m)
                energy[m] += power * weights[b][m];
        }
        for (double& e : energy)
            e = std::log(e + 1.0e-8);
        for (int c = 0; c < coefficients; ++c) {
            double sum = 0.0;
            for (int m = 0; m < mel_bands; ++m)
                sum += energy[static_cast<std::size_t>(m)] * std::cos(std::numbers::pi * c * (m + 0.5) / mel_bands);
            out[f][static_cast<std::size_t>(c)] = static_cast<float>(sum);
        }
    }
    for (std::size_t c = 0; c < coefficients; ++c) {
        double mean = 0.0;
        for (const auto& frame : out)
            mean += frame[c];
        mean /= static_cast<double>(out.size());
        double variance = 0.0;
        for (const auto& frame : out)
            variance += (frame[c] - mean) * (frame[c] - mean);
        const double deviation = std::sqrt(variance / static_cast<double>(out.size())) + 1.0e-6;
        for (auto& frame : out)
            frame[c] = static_cast<float>((frame[c] - mean) / deviation);
    }
    return out;
}

} // namespace

TimeMap::TimeMap(std::vector<double> to, double hop, double offset, double from_seconds, double to_seconds)
    : to_(std::move(to)), hop_(hop), offset_(offset), from_seconds_(from_seconds), to_seconds_(to_seconds)
{
}

double TimeMap::operator()(double seconds) const noexcept
{
    if (to_.empty() || from_seconds_ <= 0.0)
        return std::clamp(seconds, 0.0, to_seconds_);
    // Frame f's middle is at f * hop + offset in both audios.
    const double f = std::clamp((seconds - offset_) / hop_, 0.0, static_cast<double>(to_.size() - 1));
    const auto i = static_cast<std::size_t>(f);
    const double frac = f - static_cast<double>(i);
    const double j = i + 1 < to_.size() ? to_[i] + (to_[i + 1] - to_[i]) * frac : to_[i];
    double t = j * hop_ + offset_;
    // The ends: before the first middle, and after the last, in proportion.
    if (seconds < offset_)
        t = seconds / offset_ * (to_.front() * hop_ + offset_);
    const double last_from = static_cast<double>(to_.size() - 1) * hop_ + offset_;
    if (seconds > last_from && from_seconds_ > last_from) {
        const double last_to = to_.back() * hop_ + offset_;
        t = last_to + (seconds - last_from) / (from_seconds_ - last_from) * (to_seconds_ - last_to);
    }
    return std::clamp(t, 0.0, to_seconds_);
}

TimeMap align(std::span<const float> from, double from_rate, std::span<const float> to, double to_rate)
{
    const double from_seconds = static_cast<double>(from.size()) / from_rate;
    const double to_seconds = static_cast<double>(to.size()) / to_rate;
    if (from.empty() || to.empty())
        return TimeMap({}, hop_seconds, window_seconds / 2, from_seconds, to_seconds);
    const auto a = mfccs(from, from_rate);
    const auto b = mfccs(to, to_rate);
    const std::size_t n = a.size();
    const std::size_t m = b.size();

    // A band round the straight line from corner to corner: a voice can be
    // ahead or behind by up to a third of the length (and half a second).
    const double slope = static_cast<double>(m) / static_cast<double>(n);
    const double band = std::max(50.0, 0.33 * static_cast<double>(std::max(n, m)));
    std::vector<std::size_t> lo(n);
    std::vector<std::size_t> hi(n);
    for (std::size_t i = 0; i < n; ++i) {
        const double centre = static_cast<double>(i) * slope;
        lo[i] = static_cast<std::size_t>(std::max(0.0, centre - band));
        hi[i] = std::min(m - 1, static_cast<std::size_t>(centre + band));
    }
    lo[0] = 0;
    hi[n - 1] = m - 1;
    // The band's cells, row by row.
    std::vector<std::size_t> row(n + 1, 0);
    for (std::size_t i = 0; i < n; ++i)
        row[i + 1] = row[i] + (hi[i] - lo[i] + 1);
    constexpr float far = std::numeric_limits<float>::infinity();
    std::vector<float> cost(row[n], far);
    const auto at = [&](std::size_t i, std::size_t j) -> float {
        return j < lo[i] || j > hi[i] ? far : cost[row[i] + (j - lo[i])];
    };
    const auto distance = [&](std::size_t i, std::size_t j) {
        float d = 0.0f;
        for (std::size_t c = 0; c < coefficients; ++c) {
            const float x = a[i][c] - b[j][c];
            d += x * x;
        }
        return std::sqrt(d);
    };
    // Steps: diagonal (counted twice, so a path's length doesn't favour it),
    // or one frame of either, which costs a little more (issue #399, ADR
    // 0427): without it the path stalls and races where a voice's rhythm
    // isn't eSpeak NG's (ljspeech's long first "the"), 150 ms off and more.
    for (std::size_t i = 0; i < n; ++i)
        for (std::size_t j = lo[i]; j <= hi[i]; ++j) {
            const float d = distance(i, j);
            float best = i == 0 && j == 0 ? 0.0f : far;
            if (i > 0 && j > 0)
                best = std::min(best, at(i - 1, j - 1) + d);
            if (i > 0)
                best = std::min(best, at(i - 1, j) + step_cost);
            if (j > 0 && j - 1 >= lo[i])
                best = std::min(best, cost[row[i] + (j - 1 - lo[i])] + step_cost);
            cost[row[i] + (j - lo[i])] = best + d;
        }

    // Back from the end: each frame of `from` gets the middle of the frames
    // of `to` it was matched with.
    std::vector<double> sum(n, 0.0);
    std::vector<int> count(n, 0);
    std::size_t i = n - 1;
    std::size_t j = m - 1;
    while (true) {
        sum[i] += static_cast<double>(j);
        ++count[i];
        if (i == 0 && j == 0)
            break;
        // The step the cost came by, weighed as it was.
        const float diagonal = i > 0 && j > 0 ? at(i - 1, j - 1) + distance(i, j) : far;
        const float up = i > 0 ? at(i - 1, j) + step_cost : far;
        const float left = j > 0 ? at(i, j - 1) + step_cost : far;
        if (diagonal <= up && diagonal <= left) {
            --i;
            --j;
        } else if (up <= left) {
            --i;
        } else {
            --j;
        }
    }
    std::vector<double> map(n);
    for (std::size_t k = 0; k < n; ++k)
        map[k] = count[k] > 0 ? sum[k] / count[k] : (k > 0 ? map[k - 1] : 0.0);
    for (std::size_t k = 1; k < n; ++k)
        map[k] = std::max(map[k], map[k - 1]);
    return TimeMap(std::move(map), hop_seconds, window_seconds / 2, from_seconds, to_seconds);
}

} // namespace pun::speech::neural
