// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The REVERB's network (issue #50; return B's until issue #221, now the
// REVERB TRACK FX's): its CPU per block, and no denormal slowdown in a
// dying tail. The network alone, 128-frame blocks at 48 kHz: an impulse,
// then 30 s of a silent but used input (has_input stays true, so it keeps
// running and never goes idle) with Decay 0.5 s. The tail falls 120 dB a second, through the
// float range where denormals would start (about 6 s) long before the
// end. Gated in release builds only; recorded in the as-built ADR.
//
// Made robust against a loaded machine (issue #203):
// - Counting, not timing: no output sample of the tail is ever subnormal,
//   and the output is exact silence long before the denormal range.
// - The timing is interleaved: every tail block is timed next to a block
//   of a second reverb with noise in (the same code, an active input), in
//   alternating order, so both see the same load. Each second compares
//   the tail's median block time with the active reverb's median over the
//   same second; medians ignore preemptions. The gate is the worst
//   second's ratio of the best of three attempts (a real slowdown fails
//   every attempt; scheduling noise doesn't repeat).
// - The absolute budget check uses the median block time with noise in.

#include "support/benchmark.hpp"

#include <pun/engine/reverb_network.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <random>
#include <vector>

using pun::engine::ReverbNetwork;
using pun::engine::ReverbParam;

namespace {

constexpr double rate = 48000.0;
constexpr std::uint32_t block = 128;
constexpr int blocks_per_second = 375; // 48000 / 128
constexpr int tail_seconds = 31;
constexpr int attempts = 3;

double median(std::vector<double> v)
{
    std::sort(v.begin(), v.end());
    return pun::test::percentile_sorted(v, 0.5);
}

double micros(std::int64_t ticks)
{
    return 1e6 * pun::test::bench_seconds(ticks);
}

struct TailRun {
    std::vector<double> tail_median;   // per second, us per block
    std::vector<double> active_median; // per second, us per block
    double worst_ratio = 0.0;          // seconds 1.. : tail / active
    long long subnormal_samples = 0;
    int last_nonzero_second = -1;
    bool running = false;
};

// One attempt: a fresh dying tail interleaved with a fresh active reverb.
TailRun run_tail(std::mt19937& gen)
{
    std::uniform_real_distribution<float> dist(-0.3f, 0.3f);
    std::vector<float> tl(block), tr(block), al(block), ar(block);
    ReverbNetwork tail;
    REQUIRE(tail.set_param(ReverbParam::decay, 0.5f));
    tail.prepare(rate);
    ReverbNetwork active;
    active.prepare(rate);

    TailRun out;
    std::vector<double> t_us(blocks_per_second);
    std::vector<double> a_us(blocks_per_second);
    for (int s = 0; s < tail_seconds; ++s) {
        bool nonzero = false;
        for (int b = 0; b < blocks_per_second; ++b) {
            std::fill(tl.begin(), tl.end(), 0.0f);
            std::fill(tr.begin(), tr.end(), 0.0f);
            if (s == 0 && b == 0) {
                tl[0] = 1.0f;
                tr[0] = 1.0f;
            }
            for (std::uint32_t i = 0; i < block; ++i) {
                al[i] = dist(gen);
                ar[i] = dist(gen);
            }
            const auto time_tail = [&] {
                const auto t0 = pun::test::bench_ticks();
                (void)tail.process(tl.data(), tr.data(), block, true, false);
                t_us[static_cast<std::size_t>(b)] = micros(pun::test::bench_ticks() - t0);
            };
            const auto time_active = [&] {
                const auto t0 = pun::test::bench_ticks();
                (void)active.process(al.data(), ar.data(), block, true, false);
                a_us[static_cast<std::size_t>(b)] = micros(pun::test::bench_ticks() - t0);
            };
            if (b % 2 == 0) {
                time_tail();
                time_active();
            } else {
                time_active();
                time_tail();
            }
            for (std::uint32_t i = 0; i < block; ++i) {
                for (const float x : {tl[i], tr[i]}) {
                    if (std::fpclassify(x) == FP_SUBNORMAL) {
                        ++out.subnormal_samples;
                    }
                    if (x != 0.0f) {
                        nonzero = true;
                    }
                }
            }
        }
        if (nonzero) {
            out.last_nonzero_second = s;
        }
        out.tail_median.push_back(median(t_us));
        out.active_median.push_back(median(a_us));
        if (s > 0) {
            out.worst_ratio = std::max(out.worst_ratio, out.tail_median.back() / out.active_median.back());
        }
    }
    out.running = tail.running();
    return out;
}

} // namespace

TEST_CASE("reverb: CPU per block, and a silent tail decaying for 30 s doesn't slow down", "[reverb][benchmark]")
{
    const pun::test::BenchmarkThreadScope scope;
    pun::test::spin_cpu(0.1);
    std::vector<float> l(block, 0.0f);
    std::vector<float> r(block, 0.0f);
    std::mt19937 gen(5);

    // Steady: noise in, every parameter at its default (Size 0.5, Decay 2 s,
    // Damp 0.4). The median block over 5 x 2 s.
    std::vector<double> noise;
    {
        ReverbNetwork rev;
        rev.prepare(rate);
        std::uniform_real_distribution<float> dist(-0.3f, 0.3f);
        for (int b = 0; b < blocks_per_second * 10; ++b) {
            for (std::uint32_t i = 0; i < block; ++i) {
                l[i] = dist(gen);
                r[i] = dist(gen);
            }
            const auto t0 = pun::test::bench_ticks();
            (void)rev.process(l.data(), r.data(), block, true, false);
            noise.push_back(micros(pun::test::bench_ticks() - t0));
        }
    }
    const double noise_us = median(noise);

    // A size sweep (every line gliding, the loop gains ramping) as the worst case.
    std::vector<double> glide;
    {
        ReverbNetwork rev;
        rev.prepare(rate);
        for (int b = 0; b < blocks_per_second * 4; ++b) {
            (void)rev.set_param(ReverbParam::size, (b / 200) % 2 == 0 ? 1.0f : 0.0f);
            std::fill(l.begin(), l.end(), 0.1f);
            std::fill(r.begin(), r.end(), -0.1f);
            const auto t0 = pun::test::bench_ticks();
            (void)rev.process(l.data(), r.data(), block, true, false);
            glide.push_back(micros(pun::test::bench_ticks() - t0));
        }
    }
    const double glide_us = median(glide);

    // The dying tail, best of three attempts for the timing.
    std::vector<TailRun> runs;
    for (int a = 0; a < attempts; ++a) {
        runs.push_back(run_tail(gen));
    }

    const double budget = 1e6 * block / rate;
    std::printf("reverb (%s, %s): us per block of %u at 48 kHz (budget %.0f us), medians\n",
                pun::test::is_release_build() ? "release" : "debug", scope.description().c_str(), block, budget);
    std::printf("  noise in, defaults:      %.2f us (%.3f%% of the budget)\n", noise_us, 100.0 * noise_us / budget);
    std::printf("  Size sweeping (gliding): %.2f us\n", glide_us);
    double best_ratio = 1e9;
    for (std::size_t a = 0; a < runs.size(); ++a) {
        const TailRun& run = runs[a];
        std::printf("  attempt %zu, dying tail per second (Decay 0.5 s, silent but used return), tail / active:\n   ",
                    a + 1);
        for (std::size_t s = 0; s < run.tail_median.size(); ++s) {
            std::printf(" %.2f/%.2f", run.tail_median[s], run.active_median[s]);
        }
        std::printf("\n  worst later second, tail / active: %.2f; last non-zero second %d; subnormal samples %lld\n",
                    run.worst_ratio, run.last_nonzero_second, run.subnormal_samples);
        best_ratio = std::min(best_ratio, run.worst_ratio);

        // Counting: exact silence well before the denormal range (about 6 s
        // at 120 dB a second), never a subnormal on the way.
        CHECK(run.running);
        CHECK(run.subnormal_samples == 0);
        CHECK(run.last_nonzero_second >= 0);
        CHECK(run.last_nonzero_second < 6);
    }
    std::printf("  best attempt's worst ratio: %.2f\n", best_ratio);

    if (pun::test::is_release_build()) {
        // Medians, interleaved, best of three: 1.02-1.10 under a full
        // load (issue #203). With the flush taken out, this machine's tail
        // ran at 1.6x (the denormals last a few seconds, then underflow to
        // 0); the counting checks above are what catch that. This gate
        // catches a gross slowdown, without flaking.
        CHECK(best_ratio < 2.0);
        // About 6 us measured (ADR 0091); 2% of the budget is ~9x headroom.
        CHECK(noise_us < 0.02 * budget);
        CHECK(glide_us < 0.05 * budget);
    }
}
