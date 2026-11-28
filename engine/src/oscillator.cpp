// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/engine/oscillator.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

namespace pun::engine {

namespace {

// The zeroth-order modified Bessel function (the Kaiser window's).
double bessel_i0(double x) noexcept
{
    double sum = 1.0;
    double term = 1.0;
    for (int k = 1; k < 50; ++k) {
        const double h = x / (2.0 * k);
        term *= h * h;
        sum += term;
    }
    return sum;
}

// The band-limited step: the running integral of a Kaiser-windowed sinc
// (beta 8, cut off at 0.40 x the sample rate) over +-osc_blep_half samples,
// sampled osc_blep_resolution times a sample, from 0 to exactly 1.
std::array<float, osc_blep_table_size> make_blep_table() noexcept
{
    constexpr double cutoff = 0.40; // cycles per sample
    constexpr double beta = 8.0;
    constexpr int n = 2 * osc_blep_half * osc_blep_resolution;
    std::array<double, n + 1> impulse{};
    for (int k = 0; k <= n; ++k) {
        const double t = -osc_blep_half + static_cast<double>(k) / osc_blep_resolution;
        const double x = t / osc_blep_half;
        const double window = bessel_i0(beta * std::sqrt(std::max(0.0, 1.0 - x * x))) / bessel_i0(beta);
        const double sinc = t == 0.0 ? 2.0 * cutoff : std::sin(2.0 * std::numbers::pi * cutoff * t) / (std::numbers::pi * t);
        impulse[static_cast<std::size_t>(k)] = sinc * window;
    }
    std::array<double, n + 1> sum{};
    double total = 0.0;
    for (int k = 1; k <= n; ++k) {
        total += 0.5 * (impulse[static_cast<std::size_t>(k)] + impulse[static_cast<std::size_t>(k - 1)]);
        sum[static_cast<std::size_t>(k)] = total;
    }
    std::array<float, osc_blep_table_size> table{};
    for (int k = 0; k <= n; ++k) {
        table[static_cast<std::size_t>(k)] = static_cast<float>(sum[static_cast<std::size_t>(k)] / total);
    }
    table[n + 1] = 1.0f; // the interpolation's guard
    return table;
}

// Built during static initialisation, before anything renders: reading it
// takes no lock (a function-local static would).
const std::array<float, osc_blep_table_size> blep_table = make_blep_table();

} // namespace

const float* osc_blep_table() noexcept { return blep_table.data(); }

void clamp_osc(OscSettings& osc) noexcept
{
    switch (osc.wave) {
    case OscWave::none:
    case OscWave::sine:
    case OscWave::triangle:
    case OscWave::saw:
    case OscWave::square:
    case OscWave::noise: break;
    default: osc.wave = OscWave::none; break;
    }
    osc.oct = std::clamp(osc.oct, OscSettings::min_oct, OscSettings::max_oct);
    osc.cents = std::isfinite(osc.cents) ? std::clamp(osc.cents, -OscSettings::max_cents, OscSettings::max_cents) : 0.0;
}

} // namespace pun::engine
