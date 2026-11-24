// Return B's REVERB (issue #50): its CPU per block, and no denormal
// slowdown in a dying tail. The reverb alone, 128-frame blocks at 48 kHz:
// an impulse, then 30 s of a silent but used return (the sends on, their
// tracks silent: has_input stays true, so it keeps running and never goes
// idle) with Decay 0.5 s. The tail falls 120 dB a second, through the
// float range where denormals would start (about 6 s) long before the
// end. Each second's mean block time is compared with the first second's.
// Gated in release builds only; recorded in the as-built ADR.

#include "support/benchmark.hpp"

#include <pun/engine/return_reverb.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <random>
#include <vector>

using pun::engine::ReturnReverb;
using pun::engine::ReverbParam;

namespace {

constexpr double rate = 48000.0;
constexpr std::uint32_t block = 128;
constexpr int blocks_per_second = 375; // 48000 / 128

} // namespace

TEST_CASE("reverb: CPU per block, and a silent tail decaying for 30 s doesn't slow down", "[reverb][benchmark]")
{
    using clock = std::chrono::steady_clock;
    std::vector<float> l(block, 0.0f);
    std::vector<float> r(block, 0.0f);

    // Steady: noise in, every parameter at its default (Size 0.5, Decay 2 s, Damp 0.4).
    double noise_us = 1e9;
    {
        ReturnReverb rev;
        rev.prepare(rate);
        std::mt19937 gen(5);
        std::uniform_real_distribution<float> dist(-0.3f, 0.3f);
        for (int run = 0; run < 5; ++run) {
            double total = 0.0;
            for (int b = 0; b < blocks_per_second * 2; ++b) {
                for (std::uint32_t i = 0; i < block; ++i) {
                    l[i] = dist(gen);
                    r[i] = dist(gen);
                }
                const auto t0 = clock::now();
                (void)rev.process(l.data(), r.data(), block, true, false);
                total += std::chrono::duration<double, std::micro>(clock::now() - t0).count();
            }
            noise_us = std::min(noise_us, total / (blocks_per_second * 2));
        }
    }

    // A size sweep (every line gliding, the loop gains ramping) as the worst case.
    double glide_us = 0.0;
    {
        ReturnReverb rev;
        rev.prepare(rate);
        double total = 0.0;
        int n = 0;
        for (int b = 0; b < blocks_per_second * 4; ++b) {
            (void)rev.set_param(ReverbParam::size, (b / 200) % 2 == 0 ? 1.0f : 0.0f);
            std::fill(l.begin(), l.end(), 0.1f);
            std::fill(r.begin(), r.end(), -0.1f);
            const auto t0 = clock::now();
            (void)rev.process(l.data(), r.data(), block, true, false);
            total += std::chrono::duration<double, std::micro>(clock::now() - t0).count();
            ++n;
        }
        glide_us = total / n;
    }

    // The dying tail.
    ReturnReverb rev;
    REQUIRE(rev.set_param(ReverbParam::decay, 0.5f));
    rev.prepare(rate);
    std::vector<double> per_second;
    float last_peak = 1.0f;
    for (int s = 0; s < 31; ++s) {
        double total = 0.0;
        float peak = 0.0f;
        for (int b = 0; b < blocks_per_second; ++b) {
            std::fill(l.begin(), l.end(), 0.0f);
            std::fill(r.begin(), r.end(), 0.0f);
            if (s == 0 && b == 0) {
                l[0] = 1.0f;
                r[0] = 1.0f;
            }
            const auto t0 = clock::now();
            (void)rev.process(l.data(), r.data(), block, true, false);
            total += std::chrono::duration<double, std::micro>(clock::now() - t0).count();
            for (std::uint32_t i = 0; i < block; ++i) {
                peak = std::max({peak, std::abs(l[i]), std::abs(r[i])});
            }
        }
        per_second.push_back(total / blocks_per_second);
        last_peak = peak;
    }
    CHECK(rev.running());
    CHECK(last_peak == 0.0f);

    const double budget = 1e6 * block / rate;
    std::printf("reverb (%s): us per block of %u at 48 kHz (budget %.0f us)\n",
                pun::test::is_release_build() ? "release" : "debug", block, budget);
    std::printf("  noise in, defaults:      %.2f us (%.3f%% of the budget)\n", noise_us, 100.0 * noise_us / budget);
    std::printf("  Size sweeping (gliding): %.2f us\n", glide_us);
    std::printf("  dying tail, per second (Decay 0.5 s, silent but used return):\n   ");
    for (std::size_t s = 0; s < per_second.size(); ++s) {
        std::printf(" %.2f", per_second[s]);
    }
    std::printf("\n");
    const double first = per_second[0];
    const double worst = *std::max_element(per_second.begin() + 1, per_second.end());
    std::printf("  worst later second / first: %.2f\n", worst / first);
    if (pun::test::is_release_build()) {
        // A denormal slowdown is 10x or worse; allow scheduling noise.
        CHECK(worst < 2.0 * first);
    }
}
