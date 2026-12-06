// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/engine/resampler.hpp>

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace pun::engine {

namespace {

constexpr double pi = 3.14159265358979323846;

// Modified Bessel function of the first kind, order 0 (power series).
double bessel_i0(double x)
{
    const double q = 0.25 * x * x;
    double term = 1.0;
    double sum = 1.0;
    for (int k = 1; k < 200; ++k) {
        term *= q / (static_cast<double>(k) * static_cast<double>(k));
        sum += term;
        if (term < sum * 1e-17) {
            break;
        }
    }
    return sum;
}

} // namespace

SincTable::SincTable()
{
    constexpr int n = taps * phases;
    kernel_.assign(static_cast<std::size_t>(n) + 2, 0.0f);
    const double i0_beta = bessel_i0(kaiser_beta);
    for (int j = 0; j <= n; ++j) {
        if (j % phases == 0) {
            // Integer t: exactly 1 at the centre, exactly 0 elsewhere, so an
            // integer position reads the frame itself.
            kernel_[static_cast<std::size_t>(j)] = j == half_taps * phases ? 1.0f : 0.0f;
            continue;
        }
        const double t = static_cast<double>(j) / phases - half_taps;
        const double x = t / half_taps;
        const double window = bessel_i0(kaiser_beta * std::sqrt(std::max(0.0, 1.0 - x * x))) / i0_beta;
        const double sinc = std::sin(pi * t) / (pi * t);
        kernel_[static_cast<std::size_t>(j)] = static_cast<float>(sinc * window);
    }
    polyphase_.assign(static_cast<std::size_t>(phases + 1) * taps, 0.0f);
    for (int p = 0; p <= phases; ++p) {
        for (int k = 0; k < taps; ++k) {
            polyphase_[static_cast<std::size_t>(p) * taps + static_cast<std::size_t>(k)] =
                kernel_[static_cast<std::size_t>((k + 1) * phases - p)];
        }
    }
}

float SincResampler::read_scaled(const float* channel, double position, double scale) const noexcept
{
    // y = 1/scale * sum_i x[i] h((i - position) / scale), over the frames
    // strictly inside the stretched kernel's support.
    const double inv = 1.0 / scale;
    const double half = SincTable::half_taps * scale;
    const std::int64_t first = detail::floor_frame(position - half) + 1;
    std::int64_t last = detail::floor_frame(position + half);
    if (static_cast<double>(last) == position + half) {
        --last;
    }
    // u: where frame i falls in the continuous table, in table steps, as
    // 32.32 fixed point (an integer add per tap, no floating-point chain).
    // u is in (0, taps * phases) up to rounding: clamped at 0; one at the top
    // edge reads the trailing zero.
    constexpr double one = 4294967296.0; // 2^32
    const double u0 = ((static_cast<double>(first) - position) * inv + SincTable::half_taps) * SincTable::phases;
    std::int64_t u = static_cast<std::int64_t>(std::max(u0, 0.0) * one);
    const auto du = static_cast<std::int64_t>(inv * SincTable::phases * one);
    const float* h = table_->kernel();
    float acc0 = 0.0f;
    float acc1 = 0.0f;
    std::int64_t i = first;
    auto tap = [&](std::int64_t frame) {
        const auto j = static_cast<std::size_t>(u >> 32);
        const float fr = static_cast<float>(u & 0xFFFFFFFF) * (1.0f / 4294967296.0f);
        const float h0 = h[j];
        const float c = h0 + fr * (h[j + 1] - h0);
        u += du;
        return channel[frame] * c;
    };
    for (; i + 1 <= last; i += 2) {
        acc0 += tap(i);
        acc1 += tap(i + 1);
    }
    if (i <= last) {
        acc0 += tap(i);
    }
    return (acc0 + acc1) * static_cast<float>(inv);
}

void SincResampler::read_scaled_pair(const float* c0, const float* c1, double position, double scale, float& a,
                                     float& b) const noexcept
{
    // read_scaled's sums, in its order (bit for bit), for both channels.
    const double inv = 1.0 / scale;
    const double half = SincTable::half_taps * scale;
    const std::int64_t first = detail::floor_frame(position - half) + 1;
    std::int64_t last = detail::floor_frame(position + half);
    if (static_cast<double>(last) == position + half) {
        --last;
    }
    constexpr double one = 4294967296.0; // 2^32
    const double u0 = ((static_cast<double>(first) - position) * inv + SincTable::half_taps) * SincTable::phases;
    std::int64_t u = static_cast<std::int64_t>(std::max(u0, 0.0) * one);
    const auto du = static_cast<std::int64_t>(inv * SincTable::phases * one);
    const float* h = table_->kernel();
    const auto weight = [&]() {
        const auto j = static_cast<std::size_t>(u >> 32);
        const float fr = static_cast<float>(u & 0xFFFFFFFF) * (1.0f / 4294967296.0f);
        const float h0 = h[j];
        u += du;
        return h0 + fr * (h[j + 1] - h0);
    };
    float a0 = 0.0f;
    float a1 = 0.0f;
    float b0 = 0.0f;
    float b1 = 0.0f;
    std::int64_t i = first;
    for (; i + 1 <= last; i += 2) {
        const float w0 = weight();
        const float w1 = weight();
        a0 += c0[i] * w0;
        a1 += c0[i + 1] * w1;
        b0 += c1[i] * w0;
        b1 += c1[i + 1] * w1;
    }
    if (i <= last) {
        const float w = weight();
        a0 += c0[i] * w;
        b0 += c1[i] * w;
    }
    a = (a0 + a1) * static_cast<float>(inv);
    b = (b0 + b1) * static_cast<float>(inv);
}

std::vector<float> resample(std::span<const float> input, double step, const SincTable& table)
{
    if (!(step > 0.0) || !std::isfinite(step)) {
        throw std::invalid_argument("resample: step must be > 0");
    }
    const std::size_t frames = input.size();
    if (frames == 0) {
        return {};
    }
    const double scale = std::max(step, 1.0);
    const auto guard = static_cast<std::size_t>(std::ceil(SincTable::half_taps * scale)) + 2;
    std::vector<float> padded(guard + frames + guard, 0.0f);
    std::copy(input.begin(), input.end(), padded.begin() + static_cast<std::ptrdiff_t>(guard));
    const float* base = padded.data() + guard;

    const auto end = static_cast<double>(frames);
    auto count = static_cast<std::size_t>(std::ceil(end / step));
    while (count > 0 && static_cast<double>(count - 1) * step >= end) {
        --count;
    }
    while (static_cast<double>(count) * step < end) {
        ++count;
    }
    std::vector<float> out(count);
    const SincResampler r(table);
    for (std::size_t n = 0; n < count; ++n) {
        const double position = static_cast<double>(n) * step;
        out[n] = scale > 1.0 ? r.read_scaled(base, position, scale) : r.read_unscaled(base, position);
    }
    return out;
}

} // namespace pun::engine
