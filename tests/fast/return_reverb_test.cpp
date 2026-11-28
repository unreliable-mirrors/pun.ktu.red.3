// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Return B's REVERB (issue #50, ADR 0066, 0089): a 16-line FDN with Size,
// Decay, Pre, Damp, Width, Freeze and Tail on Stop, always 100% wet. Most
// tests run the ReturnReverb on its own, a block at a time; the last ones
// run it in the engine on return B.

#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/return_reverb.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <random>
#include <vector>

using pun::engine::Command;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::Event;
using pun::engine::ProjectSnapshot;
using pun::engine::ReturnReverb;
using pun::engine::ReverbParam;
using pun::engine::SendTap;
using pun::engine::TransportAction;

namespace {

constexpr double rate = 48000.0;
constexpr std::uint32_t block = 128;
constexpr double pi = 3.14159265358979323846;

struct Stereo {
    std::vector<float> left;
    std::vector<float> right;
};

Stereo silence(std::size_t frames)
{
    return {std::vector<float>(frames, 0.0f), std::vector<float>(frames, 0.0f)};
}

Stereo noise(std::size_t frames, float amplitude, unsigned seed = 1)
{
    std::mt19937 gen(seed);
    std::uniform_real_distribution<float> dist(-amplitude, amplitude);
    Stereo s = silence(frames);
    for (std::size_t i = 0; i < frames; ++i) {
        s.left[i] = dist(gen);
        s.right[i] = dist(gen);
    }
    return s;
}

// Processes `s` in place, block by block. `has_input`: forced on (a return
// whose sends are on but silent) or from the block's content; `playing_at`
// gives the transport per block; `each` runs before every block (frame).
template <typename Playing, typename Each>
void run(ReturnReverb& r, Stereo& s, bool force_input, Playing playing_at, Each each)
{
    for (std::size_t at = 0; at < s.left.size(); at += block) {
        each(at);
        const auto n = static_cast<std::uint32_t>(std::min<std::size_t>(block, s.left.size() - at));
        bool has = force_input;
        for (std::uint32_t i = 0; i < n && !has; ++i) {
            has = s.left[at + i] != 0.0f || s.right[at + i] != 0.0f;
        }
        (void)r.process(s.left.data() + at, s.right.data() + at, n, has, playing_at(at));
    }
}

void run(ReturnReverb& r, Stereo& s, bool force_input = false)
{
    run(r, s, force_input, [](std::size_t) { return false; }, [](std::size_t) {});
}

double rms(const std::vector<float>& x, std::size_t from, std::size_t to)
{
    double sum = 0.0;
    for (std::size_t i = from; i < to; ++i) {
        sum += static_cast<double>(x[i]) * x[i];
    }
    return std::sqrt(sum / static_cast<double>(to - from));
}

float max_step(const std::vector<float>& x, std::size_t from, std::size_t to)
{
    float m = 0.0f;
    for (std::size_t i = std::max<std::size_t>(from, 1); i < to; ++i) {
        m = std::max(m, std::abs(x[i] - x[i - 1]));
    }
    return m;
}

std::size_t onset(const std::vector<float>& x)
{
    for (std::size_t i = 0; i < x.size(); ++i) {
        if (x[i] != 0.0f) {
            return i;
        }
    }
    return x.size();
}

// RT60 from an impulse response (both sides): Schroeder's backward
// integration, the slope from -5 to -35 dB (T30), x 2.
double rt60(const Stereo& ir)
{
    const std::size_t n = ir.left.size();
    std::vector<double> edc(n + 1, 0.0);
    for (std::size_t i = n; i-- > 0;) {
        edc[i] = edc[i + 1] + static_cast<double>(ir.left[i]) * ir.left[i] +
                 static_cast<double>(ir.right[i]) * ir.right[i];
    }
    const double total = edc[0];
    std::size_t t5 = 0;
    std::size_t t35 = 0;
    for (std::size_t i = 0; i < n; ++i) {
        const double db = 10.0 * std::log10(edc[i] / total);
        if (t5 == 0 && db <= -5.0) {
            t5 = i;
        }
        if (db <= -35.0) {
            t35 = i;
            break;
        }
    }
    REQUIRE(t35 > t5);
    return 2.0 * static_cast<double>(t35 - t5) / rate;
}

Stereo impulse_response(float decay, float damp, double seconds, float size = 0.5f)
{
    ReturnReverb r;
    REQUIRE(r.set_param(ReverbParam::decay, decay));
    REQUIRE(r.set_param(ReverbParam::damp, damp));
    REQUIRE(r.set_param(ReverbParam::size, size));
    REQUIRE(r.set_param(ReverbParam::pre_delay, 0.0f));
    r.prepare(rate);
    Stereo s = silence(static_cast<std::size_t>(seconds * rate));
    s.left[0] = 1.0f;
    s.right[0] = 1.0f;
    run(r, s, true);
    return s;
}

} // namespace

TEST_CASE("reverb: parameters, defaults, line lengths and the buffers", "[reverb]")
{
    ReturnReverb r;
    r.prepare(rate);
    const auto s = r.status();
    CHECK(s.on);
    CHECK(s.params[static_cast<std::size_t>(ReverbParam::size)] == 0.5f);
    CHECK(s.params[static_cast<std::size_t>(ReverbParam::decay)] == 2.0f);
    CHECK(s.params[static_cast<std::size_t>(ReverbParam::pre_delay)] == 10.0f);
    CHECK(s.params[static_cast<std::size_t>(ReverbParam::damp)] == 0.4f);
    CHECK(s.params[static_cast<std::size_t>(ReverbParam::width)] == 1.0f);
    CHECK(s.params[static_cast<std::size_t>(ReverbParam::freeze)] == 0.0f);
    CHECK(s.params[static_cast<std::size_t>(ReverbParam::tail_on_stop)] == 1.0f);

    CHECK(r.set_param(ReverbParam::decay, 100.0f));
    CHECK(r.param(ReverbParam::decay) == 20.0f);
    CHECK(r.set_param(ReverbParam::pre_delay, -5.0f));
    CHECK(r.param(ReverbParam::pre_delay) == 0.0f);
    CHECK(r.set_param(ReverbParam::freeze, 0.7f));
    CHECK(r.param(ReverbParam::freeze) == 1.0f);
    CHECK_FALSE(r.set_param(ReverbParam::size, std::numeric_limits<float>::quiet_NaN()));
    CHECK(r.param(ReverbParam::size) == 0.5f);

    // 2 MB of lines (16 x 2^15 frames, one cache line apart) and 512 KB of pre-delay.
    CHECK(r.buffer_bytes() == (16u * ((1u << 15) + 16u) + 2u * (1u << 16)) * sizeof(float));

    // Distinct primes, growing with Size; the largest fits at 192 kHz.
    const auto prime = [](std::uint32_t n) {
        for (std::uint32_t d = 2; d * d <= n; ++d) {
            if (n % d == 0) {
                return false;
            }
        }
        return n > 1;
    };
    for (const double sr : {44100.0, 48000.0, 96000.0, 192000.0}) {
        std::array<std::uint32_t, ReturnReverb::line_count> small{};
        std::array<std::uint32_t, ReturnReverb::line_count> large{};
        ReturnReverb::line_lengths(0.0, sr, small);
        ReturnReverb::line_lengths(1.0, sr, large);
        for (std::size_t i = 0; i < ReturnReverb::line_count; ++i) {
            CHECK(prime(small[i]));
            CHECK(prime(large[i]));
            CHECK(large[i] > 4 * small[i]);
            CHECK(large[i] < ReturnReverb::line_frames);
            if (i > 0) {
                CHECK(small[i] > small[i - 1]);
                CHECK(large[i] > large[i - 1]);
            }
        }
        CHECK(large[0] == Catch::Approx(0.040 * sr).margin(0.0005 * sr));
        CHECK(large[15] == Catch::Approx(0.100 * sr).margin(0.0005 * sr));
        CHECK(small[0] == Catch::Approx(0.008 * sr).margin(0.0005 * sr));
    }
    // Prepared at the default Size: the lines are at their lengths.
    std::array<std::uint32_t, ReturnReverb::line_count> mid{};
    ReturnReverb::line_lengths(0.5, rate, mid);
    for (std::size_t i = 0; i < ReturnReverb::line_count; ++i) {
        CHECK(r.line_length(i) == static_cast<double>(mid[i]));
    }
}

TEST_CASE("reverb: RT60 follows Decay (measured)", "[reverb]")
{
    SECTION("Damp 0: the broadband RT60 is Decay")
    {
        for (const float decay : {0.3f, 0.5f, 1.0f, 2.0f, 4.0f, 8.0f}) {
            const Stereo ir = impulse_response(decay, 0.0f, 0.7 * decay + 0.5);
            const double t = rt60(ir);
            INFO("Decay " << decay << " s: RT60 " << t << " s");
            CHECK(t == Catch::Approx(decay).epsilon(0.1));
        }
    }
    SECTION("any Size: the same RT60")
    {
        for (const float size : {0.0f, 1.0f}) {
            const Stereo ir = impulse_response(2.0f, 0.0f, 2.0, size);
            CHECK(rt60(ir) == Catch::Approx(2.0).epsilon(0.1));
        }
    }
    SECTION("Damp shortens the broadband tail, never lengthens it")
    {
        const double plain = rt60(impulse_response(2.0f, 0.0f, 2.0));
        const double half = rt60(impulse_response(2.0f, 0.5f, 2.0));
        const double full = rt60(impulse_response(2.0f, 1.0f, 2.0));
        INFO("RT60 at Damp 0 / 0.5 / 1: " << plain << " / " << half << " / " << full);
        CHECK(half < plain);
        CHECK(full < half);
        CHECK(full > 0.1 * plain);
    }
}

TEST_CASE("reverb: Pre delays the first reflection exactly", "[reverb]")
{
    for (const float pre : {0.0f, 10.0f, 100.0f, 200.0f}) {
        ReturnReverb r;
        REQUIRE(r.set_param(ReverbParam::pre_delay, pre));
        r.prepare(rate);
        Stereo s = silence(48000);
        s.left[0] = 1.0f;
        run(r, s);
        const auto expected = static_cast<std::size_t>(std::lround(pre * 48.0) + r.line_length(0));
        CHECK(onset(s.left) == expected);
        CHECK(std::abs(s.left[expected]) == Catch::Approx(0.125f)); // 1/sqrt(8) in, 1/sqrt(8) out
        CHECK(onset(s.right) > expected); // the left input reaches the right side through the matrix
    }
}

TEST_CASE("reverb: Width 0 is mono; 1 is a decorrelated stereo", "[reverb]")
{
    const auto correlation = [](const Stereo& s, std::size_t from, std::size_t to) {
        double lr = 0.0;
        double ll = 0.0;
        double rr = 0.0;
        for (std::size_t i = from; i < to; ++i) {
            lr += static_cast<double>(s.left[i]) * s.right[i];
            ll += static_cast<double>(s.left[i]) * s.left[i];
            rr += static_cast<double>(s.right[i]) * s.right[i];
        }
        return lr / std::sqrt(ll * rr);
    };
    for (const float width : {0.0f, 1.0f}) {
        ReturnReverb r;
        REQUIRE(r.set_param(ReverbParam::width, width));
        r.prepare(rate);
        Stereo s = noise(96000, 0.5f);
        std::fill(s.right.begin(), s.right.end(), 0.0f); // left only in
        std::fill(s.left.begin() + 24000, s.left.end(), 0.0f);
        run(r, s);
        if (width == 0.0f) {
            CHECK(s.left == s.right);
            CHECK(rms(s.left, 24000, 48000) > 0.01);
        } else {
            CHECK(std::abs(correlation(s, 24000, 72000)) < 0.3);
            CHECK(rms(s.right, 24000, 48000) > 0.3 * rms(s.left, 24000, 48000));
        }
    }
    SECTION("moving Width doesn't step")
    {
        ReturnReverb r;
        r.prepare(rate);
        Stereo s = noise(96000, 0.5f);
        run(r, s, false, [](std::size_t) { return false; },
            [&r](std::size_t at) { (void)r.set_param(ReverbParam::width, at < 48000 ? 1.0f : 0.0f); });
        CHECK(max_step(s.left, 48000, 50000) < 1.5f * max_step(s.left, 40000, 48000));
    }
}

TEST_CASE("reverb: Freeze holds the tail without growing and mutes the input", "[reverb]")
{
    ReturnReverb r;
    REQUIRE(r.set_param(ReverbParam::decay, 1.0f));
    r.prepare(rate);
    const std::size_t seconds = 31;
    Stereo s = noise(48000 * seconds, 0.5f, 7); // noise throughout: frozen, it isn't added
    run(r, s, true, [](std::size_t) { return false; }, [&r](std::size_t at) {
        (void)r.set_param(ReverbParam::freeze, at >= 48000 && at < 48000 * 30 ? 1.0f : 0.0f);
    });
    // Frozen from 1 s: every second from 2 s to 30 s is within 0.3 dB of the first.
    const double first = rms(s.left, 48000 * 2, 48000 * 3);
    REQUIRE(first > 0.05);
    double lo = first;
    double hi = first;
    for (std::size_t t = 2; t < 30; ++t) {
        const double v = rms(s.left, 48000 * t, 48000 * (t + 1));
        lo = std::min(lo, v);
        hi = std::max(hi, v);
    }
    INFO("frozen RMS: first " << first << ", range " << lo << " .. " << hi);
    CHECK(20.0 * std::log10(hi / first) < 0.3);
    CHECK(20.0 * std::log10(first / lo) < 0.3);
    // The level over the whole hold: no growth (29 s vs 2 s, both sides).
    CHECK(rms(s.left, 48000 * 29, 48000 * 30) <= first * 1.01);

    SECTION("a silent input into a frozen tail keeps it; unfrozen, it decays")
    {
        ReturnReverb q;
        REQUIRE(q.set_param(ReverbParam::decay, 1.0f));
        q.prepare(rate);
        Stereo x = noise(48000 * 6, 0.5f, 3);
        std::fill(x.left.begin() + 48000, x.left.end(), 0.0f);
        std::fill(x.right.begin() + 48000, x.right.end(), 0.0f);
        run(q, x, false, [](std::size_t) { return false; }, [&q](std::size_t at) {
            (void)q.set_param(ReverbParam::freeze, at >= 48000 && at < 48000 * 4 ? 1.0f : 0.0f);
        });
        const double held = rms(x.left, 48000 * 3, 48000 * 4);
        CHECK(held == Catch::Approx(rms(x.left, 48000 * 2, 48000 * 3)).epsilon(0.05));
        // Unfrozen at 4 s with Decay 1 s: -60 dB a second.
        CHECK(rms(x.left, 48000 * 5, 48000 * 6) < held * 0.01);
        CHECK(max_step(x.left, 48000 - 500, 48000 + 4000) < 1.5f * max_step(x.left, 24000, 47500));
    }
}

TEST_CASE("reverb: a dying tail reaches exact silence, never denormals", "[reverb]")
{
    ReturnReverb r;
    REQUIRE(r.set_param(ReverbParam::decay, 0.5f));
    r.prepare(rate);
    // An impulse, then 30 s of a silent but used return (has_input: it keeps running).
    Stereo s = silence(48000 * 30);
    s.left[0] = 1.0f;
    run(r, s, true);
    CHECK(r.running());
    std::size_t denormals = 0;
    std::size_t last = 0;
    for (std::size_t i = 0; i < s.left.size(); ++i) {
        for (const float v : {s.left[i], s.right[i]}) {
            if (v != 0.0f) {
                last = i;
                if (std::abs(v) < std::numeric_limits<float>::min()) {
                    ++denormals;
                }
            }
        }
    }
    INFO("last non-zero output at " << static_cast<double>(last) / rate << " s");
    CHECK(denormals == 0);
    CHECK(last < 48000 * 15); // 1e-20 is 400 dB down: 3.3 s at 120 dB/s, plus the flush's crawl
}

TEST_CASE("reverb: Size changes glide the lines, click-free, and land exactly", "[reverb]")
{
    ReturnReverb r;
    r.prepare(rate);
    Stereo s(silence(48000 * 4));
    for (std::size_t i = 0; i < s.left.size(); ++i) { // a steady 300 Hz tone into the reverb
        s.left[i] = 0.3f * static_cast<float>(std::sin(2.0 * pi * 300.0 * static_cast<double>(i) / rate));
        s.right[i] = s.left[i];
    }
    std::array<std::uint32_t, ReturnReverb::line_count> big{};
    ReturnReverb::line_lengths(1.0, rate, big);
    run(r, s, false, [](std::size_t) { return false; }, [&r](std::size_t at) {
        (void)r.set_param(ReverbParam::size, at < 48000 ? 0.5f : (at < 96000 ? 1.0f : 0.0f));
    });
    // A click is broadband. The 4th difference is a high-pass (gain
    // (2 sin(w / 2))^4: 2.4e-6 at 300 Hz, 0.017 at 3.5 kHz, 4 at 12 kHz; a
    // step of J gives up to 6 J): its largest value against the window's
    // peak, per 20 ms window. The tail held in the lines while they shrink
    // is time-compressed with them (its pitch rises, the 300 Hz up to about
    // 2 kHz), which this allows; a step of 0.3% of the peak would not.
    const auto roughness = [&s](std::size_t from, std::size_t to) {
        double worst = 0.0;
        constexpr std::size_t window = 960;
        for (std::size_t w = from; w < to; w += window) {
            double d4 = 0.0;
            double peak = 0.0;
            for (std::size_t i = w + 4; i < w + window; ++i) {
                const double v = static_cast<double>(s.left[i]) - 4.0 * s.left[i - 1] + 6.0 * s.left[i - 2] -
                                 4.0 * s.left[i - 3] + s.left[i - 4];
                d4 = std::max(d4, std::abs(v));
                peak = std::max(peak, static_cast<double>(std::abs(s.left[i])));
            }
            worst = std::max(worst, d4 / peak);
        }
        return worst;
    };
    const double steady = roughness(24000, 48000);
    const double moving = roughness(48000, 48000 * 4);
    INFO("high-pass / peak: steady " << steady << ", while Size moves " << moving);
    CHECK(steady < 1e-3);
    CHECK(moving < 0.02);
    for (std::size_t i = 0; i < ReturnReverb::line_count; ++i) {
        CHECK(r.line_length(i) == r.line_target(i)); // Size 0 reached within 2 s
        CHECK(r.line_length(i) == std::floor(r.line_length(i)));
    }
    CHECK(r.line_target(15) < big[15] / 4.0);
}

TEST_CASE("reverb: Tail on Stop", "[reverb]")
{
    const auto stop_run = [](bool tail) {
        ReturnReverb r;
        REQUIRE(r.set_param(ReverbParam::tail_on_stop, tail ? 1.0f : 0.0f));
        REQUIRE(r.set_param(ReverbParam::decay, 4.0f));
        r.prepare(rate);
        Stereo s = noise(48000 * 3, 0.5f);
        std::fill(s.left.begin() + 9600, s.left.end(), 0.0f); // 200 ms of input
        std::fill(s.right.begin() + 9600, s.right.end(), 0.0f);
        s.left[96000] = 0.5f; // played after the stop (at 2 s)
        // The transport stops at frame 24064 (a block boundary).
        run(r, s, false, [](std::size_t at) { return at < 24064; }, [](std::size_t) {});
        return s;
    };
    SECTION("on: the tail rings on")
    {
        const Stereo s = stop_run(true);
        CHECK(rms(s.left, 48000, 60000) > 0.01);
    }
    SECTION("off: faded out over 10 ms, forgotten; what is played after the stop reverberates")
    {
        const Stereo s = stop_run(false);
        CHECK(rms(s.left, 20000, 24000) > 0.03);
        for (std::size_t i = 24064 + 480; i < 96000; ++i) {
            REQUIRE(s.left[i] == 0.0f);
            REQUIRE(s.right[i] == 0.0f);
        }
        CHECK(rms(s.left, 96000, 96000 + 24000) > 0.001);
    }
}

TEST_CASE("reverb: ON / OFF and going idle", "[reverb]")
{
    SECTION("OFF is bit-exact pass-through")
    {
        ReturnReverb r;
        r.set_on(false);
        r.prepare(rate);
        const Stereo in = noise(20000, 0.7f);
        Stereo s = in;
        run(r, s);
        CHECK(s.left == in.left);
        CHECK(s.right == in.right);
        CHECK_FALSE(r.running());
    }
    SECTION("ON is 100% wet: nothing of the input before the first reflection")
    {
        ReturnReverb r;
        r.prepare(rate);
        Stereo s = noise(2000, 0.7f);
        run(r, s);
        const auto first = static_cast<std::size_t>(480 + r.line_length(0));
        for (std::size_t i = 0; i < std::min<std::size_t>(first, 2000); ++i) {
            REQUIRE(s.left[i] == 0.0f);
        }
    }
    SECTION("turning it off and on crossfades")
    {
        ReturnReverb r;
        r.prepare(rate);
        Stereo s = noise(48000 * 2, 0.2f);
        run(r, s, false, [](std::size_t) { return false; },
            [&r](std::size_t at) { r.set_on(at < 48000 || at >= 72000); });
        CHECK(max_step(s.left, 48000, 50000) < 1.2f * max_step(s.left, 30000, 48000) + 0.4f);
    }
    SECTION("with no input, it stops running once the tail is gone")
    {
        ReturnReverb r;
        REQUIRE(r.set_param(ReverbParam::decay, 1.0f));
        r.prepare(rate);
        std::vector<float> l(block, 0.0f);
        std::vector<float> rr(block, 0.0f);
        const auto quiet = [&] {
            std::fill(l.begin(), l.end(), 0.0f);
            std::fill(rr.begin(), rr.end(), 0.0f);
            return r.process(l.data(), rr.data(), block, false, false);
        };
        l[0] = 1.0f;
        CHECK(r.process(l.data(), rr.data(), block, true, false));
        int blocks = 1;
        while (quiet() && blocks < 100000) {
            ++blocks;
        }
        // -120 dB at 60 dB a second: about 2 s (the first reflection is at -18 dB).
        const double seconds = static_cast<double>(blocks) * block / rate;
        INFO("idle after " << seconds << " s");
        CHECK(seconds > 1.2);
        CHECK(seconds < 2.5);
        CHECK_FALSE(quiet());
        CHECK(std::all_of(l.begin(), l.end(), [](float v) { return v == 0.0f; }));
    }
    SECTION("frozen, it never goes idle")
    {
        ReturnReverb r;
        r.prepare(rate);
        Stereo s = noise(4800, 0.5f);
        run(r, s);
        REQUIRE(r.set_param(ReverbParam::freeze, 1.0f));
        std::vector<float> l(block, 0.0f);
        std::vector<float> rr(block, 0.0f);
        for (int b = 0; b < 48000 * 10 / static_cast<int>(block); ++b) {
            std::fill(l.begin(), l.end(), 0.0f);
            std::fill(rr.begin(), rr.end(), 0.0f);
            REQUIRE(r.process(l.data(), rr.data(), block, false, false));
        }
        CHECK(rms(l, 0, block) > 0.01);
    }
}

namespace {

EngineConfig manual_config()
{
    EngineConfig config = pun::test::manual_pitch_cache({}, 12);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    return config;
}

std::unique_ptr<ProjectSnapshot> dc_instrument(float value)
{
    return pun::test::sampler_snapshot(pun::test::dc_sample(value, 96000 * 4), 60, pun::test::instant_envelope(),
                                       0.0, 1.0f);
}

// MAIN's left side for `frames`, from a DC track at 0.5 sent PRE at 0 dB
// into return B, its own Level at -inf (MAIN is return B alone).
std::vector<float> return_b(bool reverb_on, std::size_t frames)
{
    auto engine = std::make_unique<Engine>(manual_config());
    engine->set_return_reverb_on(reverb_on);
    REQUIRE(engine->set_track_level(0, -std::numeric_limits<float>::infinity()));
    REQUIRE(engine->set_track_send(0, 1, 0.0f));
    REQUIRE(engine->set_track_send_tap(0, 1, SendTap::pre));
    engine->prepare(rate, block);
    engine->publish(0, dc_instrument(0.5f));
    REQUIRE(engine->push_command(Command::make_note_on(60, 1.0f)));
    std::vector<float> l(frames);
    std::vector<float> r(frames);
    for (std::size_t at = 0; at < frames; at += block) {
        float* out[] = {l.data() + at, r.data() + at};
        engine->render(nullptr, 0, out, 2, block);
        Event e{};
        while (engine->pop_event(e)) {
        }
    }
    return l;
}

} // namespace

TEST_CASE("reverb: on return B in the engine", "[reverb][engine]")
{
    const std::size_t frames = 128 * 100;
    const std::vector<float> dry = return_b(false, frames);
    const std::vector<float> wet = return_b(true, frames);
    const std::size_t start = onset(dry);
    REQUIRE(start < 1000);
    Engine engine(manual_config());
    engine.prepare(rate, block);
    CHECK(onset(wet) == start + 480 + static_cast<std::size_t>(engine.return_reverb().line_length(0)));
    CHECK(engine.return_reverb_status().on);
    CHECK(engine.set_return_reverb_param(ReverbParam::decay, 5.0f));
    CHECK(engine.return_reverb_status().params[static_cast<std::size_t>(ReverbParam::decay)] == 5.0f);
}

TEST_CASE("reverb: moving every parameter and the transport doesn't allocate or lock on the audio thread",
          "[reverb][engine][realtime][rt-guard]")
{
    if constexpr (pun::engine::audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        EngineConfig config = manual_config();
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        engine.prepare(rate, block);
        engine.publish(0, dc_instrument(0.3f));
        REQUIRE(engine.push_command(Command::make_note_on(60, 1.0f)));
        REQUIRE(engine.set_track_send(0, 1, 0.0f));
        std::vector<float> l(block);
        std::vector<float> r(block);
        for (int b = 0; b < 3000; ++b) {
            const int k = b * 7;
            if (b % 50 == 0) {
                REQUIRE(engine.set_return_reverb_param(ReverbParam::size, static_cast<float>(k % 11) / 10.0f));
                REQUIRE(engine.set_return_reverb_param(ReverbParam::decay, 0.2f + static_cast<float>(k % 200) / 10.0f));
                REQUIRE(engine.set_return_reverb_param(ReverbParam::pre_delay, static_cast<float>(k % 201)));
                REQUIRE(engine.set_return_reverb_param(ReverbParam::damp, static_cast<float>(k % 11) / 10.0f));
                REQUIRE(engine.set_return_reverb_param(ReverbParam::width, static_cast<float>(k % 5) / 4.0f));
                REQUIRE(engine.set_return_reverb_param(ReverbParam::freeze, static_cast<float>((k / 3) % 2)));
                REQUIRE(engine.set_return_reverb_param(ReverbParam::tail_on_stop, static_cast<float>((k / 2) % 2)));
                engine.set_return_reverb_on(b % 700 < 650);
                REQUIRE(engine.push_command(
                    Command::make_transport((b / 50) % 3 == 0 ? TransportAction::stop : TransportAction::start)));
            }
            float* out[] = {l.data(), r.data()};
            engine.render(nullptr, 0, out, 2, block);
            for (const float v : l) {
                REQUIRE(std::isfinite(v));
            }
            Event e{};
            while (engine.pop_event(e)) {
            }
        }
        CHECK(log.total() == 0);
        CHECK(engine.dropped_events() == 0);
    } else {
        SUCCEED("guard compiled out in release builds");
    }
}
