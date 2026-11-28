// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// BITCRUSHER (issue #45, ADR 0060): Bits (1 to 16), Downsample (sample and
// hold, no anti-alias), Dither, and the slot's Mix. The quantization steps
// and the hold rate are exact; 16 bits with no downsampling is (near)
// pass-through.

#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/effect.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/fx_chain.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <set>
#include <string>
#include <vector>

using pun::engine::Command;
using pun::engine::EffectParams;
using pun::engine::EffectType;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::Event;
using B = pun::engine::BitcrusherEffect;

namespace {

constexpr double rate = 48000.0;
constexpr double pi = 3.14159265358979323846;
constexpr std::uint32_t block = 128;

EffectParams params(float bits, float downsample, float dither = 0.0f)
{
    EffectParams p = pun::engine::default_effect_params(EffectType::bitcrusher);
    p.values[B::bits] = bits;
    p.values[B::downsample] = downsample;
    p.values[B::dither] = dither;
    return p;
}

// A prepared bitcrusher with these settings.
std::unique_ptr<B> crusher(float bits, float downsample, float dither = 0.0f)
{
    auto e = std::make_unique<B>();
    e->prepare(rate, block);
    e->set_params(params(bits, downsample, dither));
    return e;
}

// Runs `e` over the signal in place, a block at a time; `at_block` is
// called before each block with its index.
template <typename F>
void run(B& e, std::vector<float>& l, std::vector<float>& r, F&& at_block)
{
    for (std::size_t at = 0, b = 0; at < l.size(); at += block, ++b) {
        at_block(b);
        const auto n = static_cast<std::uint32_t>(std::min<std::size_t>(block, l.size() - at));
        e.process(l.data() + at, r.data() + at, n);
    }
}

void run(B& e, std::vector<float>& l, std::vector<float>& r)
{
    run(e, l, r, [](std::size_t) {});
}

std::vector<float> sine(double hz, float amplitude, std::size_t frames)
{
    std::vector<float> s(frames);
    for (std::size_t i = 0; i < frames; ++i) {
        s[i] = amplitude * static_cast<float>(std::sin(2.0 * pi * hz * static_cast<double>(i) / rate));
    }
    return s;
}

float max_jump(const std::vector<float>& s, std::size_t from, std::size_t to)
{
    float m = 0.0f;
    for (std::size_t i = from + 1; i < to; ++i) {
        m = std::max(m, std::fabs(s[i] - s[i - 1]));
    }
    return m;
}

EngineConfig manual_config()
{
    EngineConfig config = pun::test::manual_pitch_cache({}, 12);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    return config;
}

void render(Engine& engine, std::vector<float>& left, std::vector<float>& right)
{
    left.assign(block, 0.0f);
    right.assign(block, 0.0f);
    float* outputs[] = {left.data(), right.data()};
    engine.render(outputs, 2, block);
    Event e{};
    while (engine.pop_event(e)) {
    }
}

} // namespace

TEST_CASE("bitcrusher: the quantization steps are exact", "[fx][bitcrusher]")
{
    // A slow sweep over -1.5..1.5 (beyond full scale: no ceiling).
    constexpr std::size_t n = 48000;
    std::vector<float> in(n);
    for (std::size_t i = 0; i < n; ++i) {
        in[i] = -1.5f + 3.0f * static_cast<float>(i) / static_cast<float>(n - 1);
    }
    for (int bits = B::min_bits; bits <= B::max_bits; ++bits) {
        INFO("bits " << bits);
        const float step = B::step(bits);
        CHECK(step == std::ldexp(1.0f, 1 - bits));
        auto e = crusher(static_cast<float>(bits), 1.0f);
        std::vector<float> l = in;
        std::vector<float> r = in;
        run(*e, l, r);
        std::set<float> levels_in_full_scale;
        bool exact = true;
        for (std::size_t i = 0; i < n; ++i) {
            const double k = static_cast<double>(l[i]) / static_cast<double>(step);
            const double expected = std::round(static_cast<double>(in[i]) / static_cast<double>(step));
            exact = exact && k == expected && l[i] == r[i];
            if (std::fabs(in[i]) <= 1.0f) {
                levels_in_full_scale.insert(l[i]);
            }
        }
        CHECK(exact);
        // Full scale holds 2^bits + 1 levels (mid-tread: -1, 0 and +1 at 1 bit).
        if (bits <= 12) {
            CHECK(levels_in_full_scale.size() == (std::size_t{1} << bits) + 1);
        }
    }
    CHECK(B::quantize(0.3f, 1) == 0.0f);
    CHECK(B::quantize(0.6f, 1) == 1.0f);
    CHECK(B::quantize(-0.6f, 1) == -1.0f);
    CHECK(B::quantize(0.3f, 3) == 0.25f);   // step 1/4
    CHECK(B::quantize(0.3f, 8) == 38.0f / 128.0f);
    CHECK(B::quantize(1.7f, 2) == 1.5f);    // no ceiling
    CHECK(B::quantize(0.0f, 1, 0.9f) == 0.0f); // 0 stays 0, dither or not
}

TEST_CASE("bitcrusher: 16 bits with no downsampling is near pass-through", "[fx][bitcrusher]")
{
    auto e = crusher(16.0f, 1.0f);
    std::vector<float> in = sine(997.0, 0.9f, 48000);
    std::vector<float> right = sine(331.0, 0.5f, 48000);
    std::vector<float> l = in;
    std::vector<float> r = right;
    run(*e, l, r);
    double err = 0.0;
    double sig = 0.0;
    float worst = 0.0f;
    for (std::size_t i = 0; i < in.size(); ++i) {
        worst = std::max({worst, std::fabs(l[i] - in[i]), std::fabs(r[i] - right[i])});
        err += static_cast<double>(l[i] - in[i]) * (l[i] - in[i]);
        sig += static_cast<double>(in[i]) * in[i];
    }
    CHECK(worst <= 0.5f * B::step(16)); // half a 16-bit step, every frame, no delay
    CHECK(10.0 * std::log10(sig / err) > 95.0);

    // Silence stays exactly silent.
    std::vector<float> zl(block, 0.0f);
    std::vector<float> zr(block, 0.0f);
    e->process(zl.data(), zr.data(), block);
    CHECK(std::all_of(zl.begin(), zl.end(), [](float v) { return v == 0.0f; }));
    CHECK(e->tail_frames() == 0u);
}

TEST_CASE("bitcrusher: the hold rate is exact", "[fx][bitcrusher]")
{
    // A ramp of exact 16-bit values, so the output shows which frame was taken.
    constexpr std::size_t n = 20000;
    std::vector<float> in(n);
    for (std::size_t i = 0; i < n; ++i) {
        in[i] = static_cast<float>(i) / 32768.0f;
    }
    for (const float factor : {1.0f, 2.0f, 3.0f, 4.0f, 7.0f, 64.0f, 2.5f, 3.3f, 1.5f}) {
        INFO("factor " << factor);
        auto e = crusher(16.0f, factor);
        std::vector<float> l = in;
        std::vector<float> r = in;
        run(*e, l, r);
        // Taken at frames ceil(k * factor), held in between.
        std::size_t takes = 0;
        bool exact = true;
        for (std::size_t i = 0; i < n; ++i) {
            const double k = std::floor(static_cast<double>(i) / static_cast<double>(factor));
            const auto taken = static_cast<std::size_t>(std::ceil(k * static_cast<double>(factor)));
            exact = exact && l[i] == in[taken];
            takes += (i == 0 || l[i] != l[i - 1]) ? 1u : 0u;
        }
        CHECK(exact);
        // k * factor <= n - 1 for k = 0, 1, ...
        const auto expected_takes = static_cast<std::size_t>(std::floor(static_cast<double>(n - 1) / factor)) + 1;
        CHECK(takes == expected_takes);
        CHECK(e->tail_frames() == static_cast<std::uint32_t>(std::ceil(factor)) - 1u);
    }
    // Whole factors: every N frames exactly (the hold rate is rate / N).
    auto e = crusher(16.0f, 6.0f);
    std::vector<float> l = in;
    std::vector<float> r = in;
    run(*e, l, r);
    for (std::size_t i = 0; i < 600; ++i) {
        REQUIRE(l[i] == in[i - i % 6]);
    }
}

TEST_CASE("bitcrusher: dither stays on the grid and spreads the error", "[fx][bitcrusher]")
{
    constexpr int bits = 4; // step 1/8
    const float step = B::step(bits);
    constexpr std::size_t n = 48000;
    std::vector<float> l(n, 0.3f);
    std::vector<float> r(n, -0.3f);
    auto plain = crusher(static_cast<float>(bits), 1.0f);
    {
        std::vector<float> pl = l;
        std::vector<float> pr = r;
        run(*plain, pl, pr);
        CHECK(pl.back() == 0.25f); // undithered: stuck on the nearest level
    }
    auto e = crusher(static_cast<float>(bits), 1.0f, 1.0f);
    run(*e, l, r);
    double mean_l = 0.0;
    double mean_r = 0.0;
    bool on_grid = true;
    float worst = 0.0f;
    for (std::size_t i = 0; i < n; ++i) {
        on_grid = on_grid && std::round(l[i] / step) * step == l[i] && std::round(r[i] / step) * step == r[i];
        worst = std::max({worst, std::fabs(l[i] - 0.3f), std::fabs(r[i] + 0.3f)});
        mean_l += l[i];
        mean_r += r[i];
    }
    mean_l /= n;
    mean_r /= n;
    CHECK(on_grid);
    CHECK(worst <= 1.5f * step);              // TPDF: within 1.5 steps
    CHECK(mean_l == Catch::Approx(0.3).margin(0.002)); // the mean is the input
    CHECK(mean_r == Catch::Approx(-0.3).margin(0.002));
    // The two sides draw their own dither (not mirror images).
    CHECK(std::count_if(l.begin(), l.end(), [&, i = std::size_t{0}](float v) mutable { return v != -r[i++]; }) > 1000);

    // Silence stays silent with dither on.
    std::vector<float> zl(block, 0.0f);
    std::vector<float> zr(block, 0.0f);
    e->process(zl.data(), zr.data(), block);
    CHECK(std::all_of(zl.begin(), zl.end(), [](float v) { return v == 0.0f; }));

    // Downsampled: the dither is held with the sample (still a staircase).
    auto h = crusher(static_cast<float>(bits), 8.0f, 1.0f);
    std::vector<float> hl(4096, 0.3f);
    std::vector<float> hr(4096, 0.3f);
    run(*h, hl, hr);
    for (std::size_t i = 0; i < hl.size(); ++i) {
        REQUIRE(hl[i] == hl[i - i % 8]);
    }
}

TEST_CASE("bitcrusher: Bits, Downsample and Dither moves don't click", "[fx][bitcrusher]")
{
    const std::uint32_t fade = static_cast<std::uint32_t>(std::lround(B::bits_fade_seconds * rate)); // 240

    // A DC of 0.3, every frame taken: 1 bit is 0, 16 bits is 0.3, 2 bits 0.5.
    // A bits change fades linearly over 5 ms from one level to the other.
    auto e = crusher(1.0f, 1.0f);
    std::vector<float> l(block * 40, 0.3f);
    std::vector<float> r(block * 40, 0.3f);
    run(*e, l, r, [&](std::size_t b) {
        if (b == 4) {
            e->set_params(params(16.0f, 1.0f));
        } else if (b == 10) {
            e->set_params(params(2.0f, 1.0f));
        } else if (b == 11) {
            e->set_params(params(9.0f, 1.0f)); // during the fade: waits for it to end
        }
    });
    CHECK(l[4 * block - 1] == 0.0f);
    CHECK(l[4 * block + fade] == B::quantize(0.3f, 16));
    CHECK(max_jump(l, 0, 10 * block) <= 0.3f / static_cast<float>(fade) + 1e-6f);
    CHECK(max_jump(l, 10 * block, 12 * block) <= 0.21f / static_cast<float>(fade));
    // The 9-bit change started at the first block after the 2-bit fade ended.
    CHECK(l[12 * block - 1] == 0.5f);
    CHECK(l.back() == B::quantize(0.3f, 9));
    CHECK(e->bits_in_use() == 9);
    CHECK(max_jump(l, 12 * block, l.size()) <= 0.21f / static_cast<float>(fade));

    // A slow sine at 8 bits: a Downsample sweep 1 -> 64 -> 1 within a block
    // or two adds no jump beyond the coarsest staircase's own step.
    std::vector<float> s = sine(30.0, 0.5f, block * 200);
    std::vector<float> coarse = s;
    {
        auto c = crusher(8.0f, 64.0f);
        std::vector<float> cr = coarse;
        run(*c, coarse, cr);
    }
    const float coarse_jump = max_jump(coarse, 0, coarse.size());
    auto d = crusher(8.0f, 1.0f);
    std::vector<float> sl = s;
    std::vector<float> sr = s;
    run(*d, sl, sr, [&](std::size_t b) {
        d->set_params(params(8.0f, b % 50 < 25 ? 64.0f : 1.0f, b % 30 < 15 ? 1.0f : 0.0f));
    });
    CHECK(max_jump(sl, 0, sl.size()) <= coarse_jump + 3.0f * B::step(8));
}

TEST_CASE("bitcrusher: parameters, names and registration", "[fx][bitcrusher]")
{
    CHECK(pun::engine::valid_effect_type(EffectType::bitcrusher));
    CHECK(std::string(pun::engine::effect_type_name(EffectType::bitcrusher)) == "BITCRUSHER");
    auto made = pun::engine::make_effect(EffectType::bitcrusher);
    REQUIRE(made != nullptr);
    CHECK(dynamic_cast<B*>(made.get()) != nullptr);
    CHECK_FALSE(made->has_dry_path()); // no phase shift: the plain dry (0081)

    const auto p = pun::engine::default_effect_params(EffectType::bitcrusher);
    CHECK(p.values[B::bits] == 8.0f);
    CHECK(p.values[B::downsample] == 4.0f);
    CHECK(p.values[B::dither] == 0.0f);

    const auto bits_for = [](float bits) {
        auto e = crusher(bits, 1.0f);
        std::vector<float> l(block, 0.1f);
        std::vector<float> r(block, 0.1f);
        e->process(l.data(), r.data(), block);
        return e->bits_in_use();
    };
    CHECK(bits_for(0.0f) == 1);
    CHECK(bits_for(-3.0f) == 1);
    CHECK(bits_for(40.0f) == 16);
    CHECK(bits_for(7.6f) == 8);
    CHECK(bits_for(std::numeric_limits<float>::quiet_NaN()) == 8);

    const auto tail_for = [](float downsample) {
        auto e = crusher(8.0f, downsample);
        std::vector<float> l(block, 0.1f);
        std::vector<float> r(block, 0.1f);
        e->process(l.data(), r.data(), block);
        return e->tail_frames();
    };
    CHECK(tail_for(0.2f) == 0u);   // clamped to 1
    CHECK(tail_for(100.0f) == 63u); // clamped to 64
    CHECK(tail_for(std::numeric_limits<float>::quiet_NaN()) == 3u); // the default, 4
}

TEST_CASE("bitcrusher: copy_state_from continues identically; reset starts afresh", "[fx][bitcrusher]")
{
    std::vector<float> s = sine(440.0, 0.7f, block * 8);
    auto a = crusher(5.0f, 3.3f, 1.0f);
    std::vector<float> l(s.begin(), s.begin() + block * 3);
    std::vector<float> r = l;
    run(*a, l, r);
    a->set_params(params(11.0f, 2.7f, 1.0f)); // a bits fade under way
    std::vector<float> l1(s.begin() + block * 3, s.begin() + block * 4);
    std::vector<float> r1 = l1;
    a->process(l1.data(), r1.data(), block);

    auto b = crusher(11.0f, 2.7f, 1.0f);
    b->copy_state_from(*a);
    std::vector<float> la(s.begin() + block * 4, s.end());
    std::vector<float> ra = la;
    std::vector<float> lb = la;
    std::vector<float> rb = la;
    run(*a, la, ra);
    run(*b, lb, rb);
    CHECK(la == lb);
    CHECK(ra == rb);

    // reset(): the next frame is taken at once, and the ramps jump to their
    // targets (dither off at once, a new Bits with no fade).
    a->set_params(params(3.0f, 2.7f, 0.0f));
    a->reset();
    std::vector<float> one(block, 0.3f);
    std::vector<float> two(block, 0.3f);
    a->process(one.data(), two.data(), block);
    CHECK(one[0] == 0.25f);
    CHECK(std::all_of(one.begin(), one.end(), [](float v) { return v == 0.25f; }));
    CHECK(a->bits_in_use() == 3);
}

TEST_CASE("bitcrusher: in a track's chain, with Mix", "[fx][bitcrusher][engine]")
{
    auto engine = std::make_unique<Engine>(manual_config());
    engine->prepare(rate, block);
    engine->publish(0, pun::test::sampler_snapshot(pun::test::dc_sample(0.05f, 480000), 60,
                                                   pun::test::instant_envelope()));
    REQUIRE(engine->push_command(Command::make_note_on(60, 1.0f, 0, 0)));
    std::vector<float> l;
    std::vector<float> r;
    render(*engine, l, r);
    const float dry = l[block / 2];
    REQUIRE(dry > 0.0f);
    REQUIRE(dry < 0.25f);

    REQUIRE(engine->set_track_fx(0, 0, EffectType::bitcrusher));
    const auto set = [&](std::size_t index, float v) { REQUIRE(engine->set_track_fx_param(0, 0, index, v)); };
    set(B::bits, 2.0f); // step 0.5: the DC rounds to 0
    CHECK(engine->track_fx(0).slots[0].params.values[B::bits] == 2.0f);
    for (int b = 0; b < 20; ++b) {
        render(*engine, l, r);
    }
    CHECK(l[block / 2] == 0.0f);

    // Mix 0.5: half the dry.
    REQUIRE(engine->set_track_fx_mix(0, 0, 0.5f));
    for (int b = 0; b < 12; ++b) {
        render(*engine, l, r);
    }
    CHECK(l[block / 2] == Catch::Approx(0.5f * dry).epsilon(1e-4));

    // 16 bits, no downsampling, Mix 1: the dry within half a 16-bit step.
    REQUIRE(engine->set_track_fx_mix(0, 0, 1.0f));
    set(B::bits, 16.0f);
    set(B::downsample, 1.0f);
    for (int b = 0; b < 12; ++b) {
        render(*engine, l, r);
    }
    CHECK(std::fabs(l[block / 2] - dry) <= 0.5f * B::step(16));
}

TEST_CASE("bitcrusher: running in every slot doesn't allocate or lock on the audio thread",
          "[fx][bitcrusher][engine][realtime][rt-guard]")
{
    if constexpr (pun::engine::audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        EngineConfig config = manual_config();
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        engine.prepare(rate, block);
        for (std::size_t t = 0; t < engine.track_count(); ++t) {
            engine.publish(t, pun::test::sampler_snapshot(pun::test::dc_sample(0.02f, 96000), 60,
                                                          pun::test::instant_envelope()));
            REQUIRE(engine.push_command(Command::make_note_on(60, 1.0f, 0, static_cast<std::uint8_t>(t))));
            for (std::size_t s = 0; s < 4; ++s) {
                REQUIRE(engine.set_track_fx(t, s, EffectType::bitcrusher));
            }
        }
        std::vector<float> l;
        std::vector<float> r;
        for (int round = 0; round < 40; ++round) {
            for (std::size_t t = 0; t < engine.track_count(); ++t) {
                const auto k = static_cast<std::size_t>(round * 5 + static_cast<int>(t) * 3);
                (void)engine.set_track_fx_param(t, k % 4, B::bits, static_cast<float>(1 + k % 16));
                (void)engine.set_track_fx_param(t, (k + 2) % 4, B::downsample, static_cast<float>(1 + k % 64));
                (void)engine.set_track_fx_param(t, (k + 3) % 4, B::dither, static_cast<float>(k % 2));
                (void)engine.set_track_fx_mix(t, (k + 1) % 4, static_cast<float>(k % 3) * 0.5f);
                if (k % 7 == 0) {
                    (void)engine.move_track_fx(t, k % 3, 1);
                }
            }
            for (int b = 0; b < 3; ++b) {
                render(engine, l, r);
                for (const float v : l) {
                    REQUIRE(std::isfinite(v));
                }
            }
        }
        CHECK(log.total() == 0);
    } else {
        SUCCEED("guard compiled out in release builds");
    }
}
