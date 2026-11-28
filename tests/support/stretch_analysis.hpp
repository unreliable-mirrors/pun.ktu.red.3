// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// Test material and measurements for the time-stretcher (issue #187):
// a synthetic drum loop with known hits, tones and chords, and the
// metrics the tests and the quality sweep report. Test code only.

#include "support/signal_analysis.hpp"

#include <pun/engine/sample.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <numbers>
#include <span>
#include <vector>

namespace pun::test {

// A deterministic noise source (the same everywhere).
class Lcg {
public:
    explicit Lcg(std::uint32_t seed) : state_(seed) {}
    double next() noexcept // -1..1
    {
        state_ = state_ * 1664525u + 1013904223u;
        return static_cast<double>(state_ >> 8) / static_cast<double>(1u << 23) - 1.0;
    }

private:
    std::uint32_t state_;
};

struct DrumLoop {
    std::shared_ptr<const engine::Sample> sample;
    std::vector<std::int64_t> hits; // onset frames
};

// Kick on beats 1 and 3, snare on 2 and 4, hats on the eighths, at `bpm`;
// every hit starts at full level on its frame. Stereo: the hats lean
// right, the snare left, the kick centred.
[[nodiscard]] inline DrumLoop drum_loop(double rate, int bars, double bpm, bool stereo, double pad_level = 0.0)
{
    const double beat = 60.0 / bpm * rate;
    const auto frames = static_cast<std::size_t>(std::llround(beat * 4.0 * bars + 0.5 * rate));
    std::vector<float> left(frames, 0.0f);
    std::vector<float> right(frames, 0.0f);
    DrumLoop loop;
    Lcg noise(12345);
    const auto add = [&](std::size_t at, double l_gain, double r_gain, auto voice, double seconds) {
        const auto n = static_cast<std::size_t>(seconds * rate);
        for (std::size_t i = 0; i < n && at + i < frames; ++i) {
            const double v = voice(static_cast<double>(i) / rate);
            left[at + i] += static_cast<float>(l_gain * v);
            right[at + i] += static_cast<float>(r_gain * v);
        }
    };
    for (int e = 0; e < bars * 8; ++e) {
        const auto at = static_cast<std::size_t>(std::llround(beat * 0.5 * e));
        loop.hits.push_back(static_cast<std::int64_t>(at));
        const int in_bar = e % 8;
        // Hat on every eighth.
        add(at, stereo ? 0.5 : 1.0, 1.0, [&](double t) { return 0.35 * noise.next() * std::exp(-t / 0.012); }, 0.08);
        if (in_bar == 0 || in_bar == 4) {
            add(at, 1.0, 1.0,
                [&](double t) {
                    const double phase = 2.0 * std::numbers::pi * (50.0 * t + (110.0 - 50.0) * 0.03 * (1.0 - std::exp(-t / 0.03)));
                    return 0.8 * std::sin(phase) * std::exp(-t / 0.15);
                },
                0.6);
        }
        if (in_bar == 2 || in_bar == 6) {
            add(at, 1.0, stereo ? 0.5 : 1.0,
                [&](double t) {
                    return (0.45 * noise.next() + 0.3 * std::sin(2.0 * std::numbers::pi * 190.0 * t)) *
                           std::exp(-t / 0.06);
                },
                0.3);
        }
    }
    if (pad_level > 0.0) {
        // A sustained pad under the hits: an A minor chord.
        for (const double f : {220.0, 261.6255653005986, 329.6275569128699}) {
            for (std::size_t i = 0; i < frames; ++i) {
                const double v = pad_level * std::sin(2.0 * std::numbers::pi * f * static_cast<double>(i) / rate);
                left[i] += static_cast<float>(v);
                right[i] += static_cast<float>(v);
            }
        }
    }
    loop.sample = stereo ? engine::Sample::make_stereo(rate, left, right) : engine::Sample::make_mono(rate, left);
    return loop;
}

// A sum of sines (`frequencies`, equal levels adding to `level`), with
// 10 ms fades at both ends.
[[nodiscard]] inline std::vector<float> tones(std::span<const double> frequencies, double rate, std::size_t frames,
                                              double level = 0.6)
{
    std::vector<float> v(frames, 0.0f);
    const double each = level / static_cast<double>(frequencies.size());
    const double fade = 0.01 * rate;
    for (std::size_t p = 0; p < frequencies.size(); ++p) {
        const double phase = 0.7 * static_cast<double>(p);
        for (std::size_t i = 0; i < frames; ++i) {
            v[i] += static_cast<float>(
                each * std::sin(2.0 * std::numbers::pi * frequencies[p] * static_cast<double>(i) / rate + phase));
        }
    }
    for (std::size_t i = 0; i < frames; ++i) {
        const double edge = std::min(static_cast<double>(i), static_cast<double>(frames - 1 - i));
        if (edge < fade) {
            v[i] *= static_cast<float>(edge / fade);
        }
    }
    return v;
}

[[nodiscard]] inline std::vector<float> mono_of(const engine::Sample& s)
{
    const auto n = static_cast<std::size_t>(s.frames());
    std::vector<float> m(n, 0.0f);
    for (std::uint32_t c = 0; c < s.channel_count(); ++c) {
        for (std::size_t i = 0; i < n; ++i) {
            m[i] += s.channel(c)[i] / static_cast<float>(s.channel_count());
        }
    }
    return m;
}

[[nodiscard]] inline std::span<const float> channel_span(const engine::Sample& s, std::uint32_t c)
{
    return {s.channel(c), static_cast<std::size_t>(s.frames())};
}

// Pearson correlation of two equal-length signals.
[[nodiscard]] inline double correlation(std::span<const float> a, std::span<const float> b) noexcept
{
    const std::size_t n = std::min(a.size(), b.size());
    double ab = 0.0;
    double aa = 0.0;
    double bb = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
        ab += static_cast<double>(a[i]) * b[i];
        aa += static_cast<double>(a[i]) * a[i];
        bb += static_cast<double>(b[i]) * b[i];
    }
    return (aa > 0.0 && bb > 0.0) ? ab / std::sqrt(aa * bb) : 0.0;
}

[[nodiscard]] inline double to_db(double ratio) noexcept
{
    return 20.0 * std::log10(std::max(ratio, 1e-12));
}

// Per-hit transient measurements of a stretched copy against its source:
// each source hit at `hits[i]` should appear, unchanged, at `expected[i]`.
struct TransientScore {
    double mean_correlation = 0.0;  // of the hit's first 20 ms, best lag within +-3 ms (1: identical)
    double worst_correlation = 1.0;
    double worst_lag_ms = 0.0;      // timing error at the best lag
    double mean_pre_echo_db = 0.0;  // energy in the 10 ms before the hit vs the 10 ms after, output minus source
    double worst_pre_echo_db = -1e9;
    double mean_attack_ratio = 0.0; // the hit's first 2 ms peak, output / source (1: as sharp)
    double worst_attack_ratio = 1e9;
};

[[nodiscard]] inline TransientScore score_transients(std::span<const float> source, std::span<const std::int64_t> hits,
                                                     std::span<const float> output,
                                                     std::span<const double> expected, double rate)
{
    TransientScore s;
    const auto len = static_cast<std::int64_t>(0.02 * rate);
    const auto lag_max = static_cast<std::int64_t>(0.003 * rate);
    const auto pre = static_cast<std::int64_t>(0.01 * rate);
    const auto attack = static_cast<std::int64_t>(0.002 * rate);
    const auto at = [](std::span<const float> x, std::int64_t i) {
        return (i >= 0 && i < static_cast<std::int64_t>(x.size())) ? static_cast<double>(x[static_cast<std::size_t>(i)])
                                                                    : 0.0;
    };
    const auto energy = [&](std::span<const float> x, std::int64_t from, std::int64_t n) {
        double e = 0.0;
        for (std::int64_t i = 0; i < n; ++i) {
            e += at(x, from + i) * at(x, from + i);
        }
        return e;
    };
    const auto peak_of = [&](std::span<const float> x, std::int64_t from, std::int64_t n) {
        double p = 0.0;
        for (std::int64_t i = 0; i < n; ++i) {
            p = std::max(p, std::fabs(at(x, from + i)));
        }
        return p;
    };
    std::size_t counted = 0;
    for (std::size_t h = 0; h < hits.size(); ++h) {
        const std::int64_t t = hits[h];
        const auto u = static_cast<std::int64_t>(std::llround(expected[h]));
        if (u + len + lag_max >= static_cast<std::int64_t>(output.size())) {
            continue;
        }
        double best = -2.0;
        std::int64_t best_lag = 0;
        const double es = energy(source, t, len);
        for (std::int64_t lag = -lag_max; lag <= lag_max; ++lag) {
            double dot = 0.0;
            for (std::int64_t i = 0; i < len; ++i) {
                dot += at(source, t + i) * at(output, u + lag + i);
            }
            const double eo = energy(output, u + lag, len);
            const double c = (es > 0.0 && eo > 0.0) ? dot / std::sqrt(es * eo) : 0.0;
            if (c > best) {
                best = c;
                best_lag = lag;
            }
        }
        const double ratio_out = energy(output, u - pre, pre) / std::max(energy(output, u, pre), 1e-30);
        const double ratio_src = energy(source, t - pre, pre) / std::max(energy(source, t, pre), 1e-30);
        // Source baseline: at most -60 dB (a hit on silence).
        const double pre_echo = 10.0 * std::log10(std::max(ratio_out, 1e-12)) -
                                10.0 * std::log10(std::max(ratio_src, 1e-6));
        const double attack_ratio = peak_of(output, u, attack) / std::max(peak_of(source, t, attack), 1e-12);
        s.mean_correlation += best;
        s.worst_correlation = std::min(s.worst_correlation, best);
        if (std::fabs(static_cast<double>(best_lag)) > std::fabs(s.worst_lag_ms * rate / 1000.0)) {
            s.worst_lag_ms = static_cast<double>(best_lag) * 1000.0 / rate;
        }
        s.mean_pre_echo_db += pre_echo;
        s.worst_pre_echo_db = std::max(s.worst_pre_echo_db, pre_echo);
        s.mean_attack_ratio += attack_ratio;
        s.worst_attack_ratio = std::min(s.worst_attack_ratio, attack_ratio);
        ++counted;
    }
    if (counted > 0) {
        s.mean_correlation /= static_cast<double>(counted);
        s.mean_pre_echo_db /= static_cast<double>(counted);
        s.mean_attack_ratio /= static_cast<double>(counted);
    }
    return s;
}

// Tonal measurements of a stretched chord whose partials are known: in
// blocks of ~85 ms over the middle of the output, a least-squares fit of
// a sine and cosine at each partial frequency.
struct ToneScore {
    double residual_db = 0.0;  // what the partials don't explain, vs the total (artefacts, phasiness)
    double warble_db = 0.0;    // the largest standard deviation of a partial's level across blocks
    double worst_cents = 0.0;  // the largest pitch error of a partial (spectral peak over the middle)
};

namespace detail {

// Solves the symmetric system a x = b (in place, Gaussian elimination
// with partial pivoting); a is n x n, row-major.
inline void solve(std::vector<double>& a, std::vector<double>& b, std::size_t n)
{
    for (std::size_t col = 0; col < n; ++col) {
        std::size_t pivot = col;
        for (std::size_t r = col + 1; r < n; ++r) {
            if (std::fabs(a[r * n + col]) > std::fabs(a[pivot * n + col])) {
                pivot = r;
            }
        }
        for (std::size_t k = 0; k < n; ++k) {
            std::swap(a[col * n + k], a[pivot * n + k]);
        }
        std::swap(b[col], b[pivot]);
        const double d = a[col * n + col];
        if (std::fabs(d) < 1e-30) {
            continue;
        }
        for (std::size_t r = 0; r < n; ++r) {
            if (r == col) {
                continue;
            }
            const double f = a[r * n + col] / d;
            for (std::size_t k = col; k < n; ++k) {
                a[r * n + k] -= f * a[col * n + k];
            }
            b[r] -= f * b[col];
        }
    }
    for (std::size_t r = 0; r < n; ++r) {
        b[r] = std::fabs(a[r * n + r]) > 1e-30 ? b[r] / a[r * n + r] : 0.0;
    }
}

} // namespace detail

[[nodiscard]] inline ToneScore score_tones(std::span<const float> output, std::span<const double> frequencies,
                                           double rate)
{
    ToneScore score;
    const std::size_t p = frequencies.size();
    const std::size_t n = 2 * p;
    const auto block = static_cast<std::size_t>(0.085 * rate);
    // The middle: skip 15 % at each end (fades, edges).
    const std::size_t from = output.size() * 15 / 100;
    const std::size_t to = output.size() - output.size() * 15 / 100;
    std::vector<std::vector<double>> levels(p);
    double residual = 0.0;
    double total = 0.0;
    for (std::size_t start = from; start + block <= to; start += block) {
        std::vector<double> a(n * n, 0.0);
        std::vector<double> b(n, 0.0);
        std::vector<double> basis(n);
        for (std::size_t i = 0; i < block; ++i) {
            const double t = static_cast<double>(start + i) / rate;
            for (std::size_t q = 0; q < p; ++q) {
                basis[2 * q] = std::cos(2.0 * std::numbers::pi * frequencies[q] * t);
                basis[2 * q + 1] = std::sin(2.0 * std::numbers::pi * frequencies[q] * t);
            }
            const double x = output[start + i];
            for (std::size_t r = 0; r < n; ++r) {
                b[r] += basis[r] * x;
                for (std::size_t c = 0; c < n; ++c) {
                    a[r * n + c] += basis[r] * basis[c];
                }
            }
        }
        detail::solve(a, b, n);
        for (std::size_t i = 0; i < block; ++i) {
            const double t = static_cast<double>(start + i) / rate;
            double fit = 0.0;
            for (std::size_t q = 0; q < p; ++q) {
                fit += b[2 * q] * std::cos(2.0 * std::numbers::pi * frequencies[q] * t) +
                       b[2 * q + 1] * std::sin(2.0 * std::numbers::pi * frequencies[q] * t);
            }
            const double x = output[start + i];
            residual += (x - fit) * (x - fit);
            total += x * x;
        }
        for (std::size_t q = 0; q < p; ++q) {
            levels[q].push_back(std::hypot(b[2 * q], b[2 * q + 1]));
        }
    }
    score.residual_db = 10.0 * std::log10(std::max(residual, 1e-30) / std::max(total, 1e-30));
    for (const auto& l : levels) {
        if (l.empty()) {
            continue;
        }
        double mean = 0.0;
        for (double v : l) {
            mean += to_db(v);
        }
        mean /= static_cast<double>(l.size());
        double var = 0.0;
        for (double v : l) {
            var += (to_db(v) - mean) * (to_db(v) - mean);
        }
        score.warble_db = std::max(score.warble_db, std::sqrt(var / static_cast<double>(l.size())));
    }
    const std::span<const float> middle = output.subspan(from, to - from);
    for (double f : frequencies) {
        const double measured = peak_frequency(middle, rate, f * std::exp2(-30.0 / 1200.0), f * std::exp2(30.0 / 1200.0));
        score.worst_cents = std::max(score.worst_cents, std::fabs(1200.0 * std::log2(measured / f)));
    }
    return score;
}

} // namespace pun::test
