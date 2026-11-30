// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// COMP as a TRACK FX (issue #255, ADR 0300): the channel COMP's compressor
// (TrackCompressor, ADR 0067 / 0088) in a slot. Its output against the
// channel COMP's bit for bit, the static curve and the attack / release
// times, the slot's Mix (parallel compression), KEY HPF, a key handed in
// with set_key (the hook for issue #256), modulation, the GR meter, the
// tail, copy_state_from, and the audio thread.

#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/comp_effect.hpp>
#include <pun/engine/effect.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/fx_chain.hpp>
#include <pun/engine/mod_params.hpp>
#include <pun/engine/track_compressor.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <random>
#include <string>
#include <vector>

using pun::engine::Command;
using pun::engine::CompEffect;
using pun::engine::CompParam;
using pun::engine::EffectParams;
using pun::engine::EffectType;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::Event;
using pun::engine::EventType;
using pun::engine::MeterEvent;
using pun::engine::TrackCompressor;

namespace {

using C = CompEffect;

constexpr double rate = 48000.0;
constexpr std::uint32_t block = 128;
constexpr double pi = 3.14159265358979323846;

EffectParams defaults()
{
    return pun::engine::default_effect_params(EffectType::comp);
}

std::unique_ptr<C> prepared(const EffectParams& p)
{
    auto e = std::make_unique<C>();
    e->prepare(rate, block);
    e->set_params(p);
    return e;
}

// Runs `l` / `r` through `e` in calls of `step` frames, in place.
void run(C& e, std::vector<float>& l, std::vector<float>& r, std::size_t from = 0, std::size_t to = 0,
         std::uint32_t step = block)
{
    to = to == 0 ? l.size() : to;
    for (std::size_t at = from; at < to; at += step) {
        const auto n = static_cast<std::uint32_t>(std::min<std::size_t>(step, to - at));
        e.process(l.data() + at, r.data() + at, n);
    }
}

std::vector<float> sine(double hz, float amp, std::size_t frames)
{
    std::vector<float> s(frames);
    for (std::size_t i = 0; i < frames; ++i) {
        s[i] = amp * static_cast<float>(std::sin(2.0 * pi * hz * static_cast<double>(i) / rate));
    }
    return s;
}

std::vector<float> noise(std::size_t frames, std::uint32_t seed, float amp = 0.5f)
{
    std::mt19937 rng(seed);
    std::uniform_real_distribution<float> u(-amp, amp);
    std::vector<float> s(frames);
    for (float& v : s) {
        v = u(rng);
    }
    return s;
}

float db(float x)
{
    return 20.0f * std::log10(x);
}

EngineConfig manual_config()
{
    EngineConfig config = pun::test::manual_pitch_cache({}, 12);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    return config;
}

std::unique_ptr<Engine> dc_engine(float value)
{
    auto engine = std::make_unique<Engine>(manual_config());
    engine->set_master_limit_on(false);
    engine->prepare(rate, block);
    engine->publish(0, pun::test::sampler_snapshot(pun::test::dc_sample(value, 480000), 60,
                                                   pun::test::instant_envelope()));
    REQUIRE(engine->push_command(Command::make_note_on(60, 1.0f, 0, 0)));
    return engine;
}

// One block; the meter events of track 0 go to `meters` (if given).
void render(Engine& engine, std::vector<float>& left, std::vector<float>& right,
            std::vector<MeterEvent>* meters = nullptr)
{
    left.assign(block, 0.0f);
    right.assign(block, 0.0f);
    float* outputs[] = {left.data(), right.data()};
    engine.render(outputs, 2, block);
    Event e{};
    while (engine.pop_event(e)) {
        if (meters != nullptr && e.type == EventType::meter && e.payload.meter.channel == 0) {
            meters->push_back(e.payload.meter);
        }
    }
}

} // namespace

TEST_CASE("comp fx: type, defaults, ranges and modulation specs", "[fx][comp]")
{
    CHECK(static_cast<int>(EffectType::comp) == 11);
    CHECK(pun::engine::valid_effect_type(EffectType::comp));
    CHECK(std::string(pun::engine::effect_type_name(EffectType::comp)) == "COMP");
    CHECK(pun::engine::default_effect_mix(EffectType::comp) == 1.0f);
    const EffectParams p = defaults();
    CHECK(p.values[C::thresh] == -18.0f);
    CHECK(p.values[C::ratio] == 4.0f);
    CHECK(p.values[C::attack] == 10.0f);
    CHECK(p.values[C::release] == 120.0f);
    CHECK(p.values[C::makeup] == 0.0f);
    CHECK(p.values[C::knee] == 6.0f);
    CHECK(p.values[C::key] == 0.0f); // SELF
    CHECK(p.values[C::key_hpf] == C::hpf_off_hz);
    CHECK_FALSE(C::hpf_on(p.values[C::key_hpf]));
    CHECK(C::key_track(p) == C::key_self);
    // 0..5 are CompParam's and modulate as the channel COMP's.
    CHECK(C::thresh == static_cast<std::size_t>(CompParam::threshold));
    CHECK(C::knee == static_cast<std::size_t>(CompParam::knee));
    for (std::size_t i = 0; i < pun::engine::comp_param_count; ++i) {
        CHECK(pun::engine::effect_mod_spec(EffectType::comp, i) == pun::engine::comp_mod_spec(i));
    }
    CHECK(pun::engine::effect_mod_spec(EffectType::comp, C::key) == nullptr); // a choice
    const auto* hpf = pun::engine::effect_mod_spec(EffectType::comp, C::key_hpf);
    REQUIRE(hpf != nullptr);
    CHECK(hpf->min == 20.0f);
    CHECK(hpf->max == 500.0f);
    CHECK(hpf->curve == pun::engine::ModCurve::log);
    auto made = pun::engine::make_effect(EffectType::comp);
    REQUIRE(made != nullptr);
    CHECK(dynamic_cast<C*>(made.get()) != nullptr);
    CHECK_FALSE(made->has_dry_path());

    // KEY: rounded and clamped to SELF .. T16; NaN keeps it.
    EffectParams k = defaults();
    k.values[C::key] = 2.6f;
    CHECK(C::key_track(k) == 3);
    k.values[C::key] = 40.0f;
    CHECK(C::key_track(k) == 16);
    k.values[C::key] = -3.0f;
    CHECK(C::key_track(k) == 0);
    auto e = prepared(defaults());
    k.values[C::key] = 5.0f;
    e->set_params(k);
    CHECK(e->key_in_use() == 5);
    k.values[C::key] = std::nanf("");
    k.values[C::key_hpf] = 9999.0f;
    e->set_params(k);
    CHECK(e->key_in_use() == 5);
    CHECK(e->hpf_hz() == 500.0f); // clamped
}

TEST_CASE("comp fx: the output is the channel COMP's, bit for bit, settings moving too", "[fx][comp]")
{
    EffectParams p = defaults();
    p.values[C::thresh] = -30.0f;
    p.values[C::ratio] = 6.0f;
    p.values[C::attack] = 2.0f;
    p.values[C::release] = 80.0f;
    p.values[C::makeup] = 5.0f;
    p.values[C::knee] = 8.0f;
    auto e = prepared(p);
    TrackCompressor ch;
    for (std::size_t i = 0; i < pun::engine::comp_param_count; ++i) {
        REQUIRE(ch.set_param(static_cast<CompParam>(i), p.values[i]));
    }
    ch.set_on(true);
    ch.prepare(rate, 960); // the channel's 20 ms smoothing

    // Bursts of noise at changing levels.
    std::vector<float> l = noise(96000, 1);
    std::vector<float> r = noise(96000, 2);
    for (std::size_t i = 0; i < l.size(); ++i) {
        const float env = (i / 6000) % 3 == 0 ? 1.0f : (i / 6000) % 3 == 1 ? 0.05f : 0.3f;
        l[i] *= env;
        r[i] *= env;
    }
    auto l2 = l;
    auto r2 = r;
    for (std::size_t at = 0; at < l.size(); at += block) {
        if (at == 48000 - 48000 % block) { // every setting moves at once, halfway
            p.values[C::thresh] = -12.0f;
            p.values[C::ratio] = 2.0f;
            p.values[C::attack] = 20.0f;
            p.values[C::release] = 300.0f;
            p.values[C::makeup] = 1.0f;
            p.values[C::knee] = 0.0f;
            e->set_params(p);
            for (std::size_t i = 0; i < pun::engine::comp_param_count; ++i) {
                REQUIRE(ch.set_param(static_cast<CompParam>(i), p.values[i]));
            }
        } else {
            e->set_params(p); // every block, as the chain does
        }
        e->process(l.data() + at, r.data() + at, block);
        ch.process(l2.data() + at, r2.data() + at, block, true);
        if (at == 24000 - 24000 % block) {
            CHECK(e->gain_reduction_db() == ch.gain_reduction_db());
            CHECK(e->gain_reduction_db() > 1.0f);
        }
    }
    CHECK(l == l2);
    CHECK(r == r2);
}

TEST_CASE("comp fx: the static curve and the knee, as the channel COMP's", "[fx][comp]")
{
    for (const float knee : {0.0f, 6.0f, 12.0f}) {
        EffectParams p = defaults();
        p.values[C::thresh] = -24.0f;
        p.values[C::ratio] = 4.0f;
        p.values[C::knee] = knee;
        p.values[C::attack] = 0.1f;
        p.values[C::release] = 5.0f;
        p.values[C::makeup] = 3.0f;
        for (float level_db = -48.0f; level_db <= 0.0f; level_db += 3.0f) {
            CAPTURE(knee, level_db);
            auto e = prepared(p);
            const float x = std::pow(10.0f, level_db / 20.0f);
            std::vector<float> l(4096, x);
            std::vector<float> r(4096, -x); // the louder side's absolute: the same
            run(*e, l, r);
            const float want = pun::engine::comp_gain_reduction_db(level_db, -24.0f, 4.0f, knee);
            CHECK(e->gain_reduction_db() == Catch::Approx(want).margin(1e-3));
            CHECK(l.back() / x == Catch::Approx(std::pow(10.0f, (3.0f - want) / 20.0f)).epsilon(1e-4));
            CHECK(r.back() == -l.back());
        }
    }
}

TEST_CASE("comp fx: attack and release time constants, as the channel COMP's", "[fx][comp]")
{
    EffectParams p = defaults();
    p.values[C::thresh] = -40.0f;
    p.values[C::ratio] = 5.0f;
    p.values[C::knee] = 0.0f;
    p.values[C::attack] = 10.0f;  // 480 frames
    p.values[C::release] = 120.0f; // 5760 frames
    auto e = prepared(p);
    // DC at -10 dBFS: the target is 0.8 x 30 = 24 dB.
    const float x = std::pow(10.0f, -10.0f / 20.0f);
    std::vector<float> l(480, x);
    std::vector<float> r(480, x);
    run(*e, l, r, 0, 0, 120);
    const float target = 24.0f;
    std::printf("comp fx: after the Attack time %.3f dB of %.1f (%.4f)\n", static_cast<double>(e->gain_reduction_db()),
                static_cast<double>(target), static_cast<double>(e->gain_reduction_db() / target));
    CHECK(e->gain_reduction_db() / target == Catch::Approx(1.0 - std::exp(-1.0)).margin(2e-3));
    // Settle, then a level below the threshold: back by 1/e in the Release time.
    std::vector<float> settle(48000, x);
    auto settle_r = settle;
    run(*e, settle, settle_r);
    REQUIRE(e->gain_reduction_db() == Catch::Approx(target).margin(1e-3));
    std::vector<float> quiet(5760, 0.001f); // -60 dBFS
    auto quiet_r = quiet;
    run(*e, quiet, quiet_r, 0, 0, 96);
    CHECK(e->gain_reduction_db() / target == Catch::Approx(std::exp(-1.0)).margin(2e-3));
}

TEST_CASE("comp fx: the slot's Mix is parallel compression, the dry the slot's input", "[fx][comp]")
{
    EffectParams p = defaults();
    p.values[C::thresh] = -36.0f;
    p.values[C::ratio] = 8.0f;
    p.values[C::attack] = 1.0f;
    const auto in_l = noise(188 * block, 5, 0.6f);
    const auto in_r = noise(188 * block, 6, 0.6f);
    // The effect alone (fully wet).
    auto wet_l = in_l;
    auto wet_r = in_r;
    {
        auto e = prepared(p);
        for (std::size_t at = 0; at < wet_l.size(); at += block) {
            e->set_params(p);
            e->process(wet_l.data() + at, wet_r.data() + at, block);
        }
    }
    for (const float mix : {0.0f, 0.35f, 1.0f}) {
        CAPTURE(mix);
        pun::engine::FxChain chain(16, 0);
        pun::engine::FxScratch scratch;
        scratch.prepare(block);
        chain.prepare(rate, block, 960);
        REQUIRE(chain.set(2, EffectType::comp));
        CHECK(chain.status().slots[2].mix == 1.0f); // a new COMP is fully wet
        for (std::size_t i = 0; i < pun::engine::effect_param_count; ++i) {
            REQUIRE(chain.set_param(2, i, p.values[i]));
        }
        REQUIRE(chain.set_mix(2, mix));
        auto l = in_l;
        auto r = in_r;
        for (std::size_t at = 0; at < l.size(); at += block) {
            (void)chain.process(l.data() + at, r.data() + at, block, true, scratch);
        }
        double worst = 0.0;
        for (std::size_t i = 0; i < l.size(); ++i) {
            const float want_l = in_l[i] * (1.0f - mix) + wet_l[i] * mix;
            const float want_r = in_r[i] * (1.0f - mix) + wet_r[i] * mix;
            worst = std::max({worst, std::fabs(static_cast<double>(l[i]) - want_l),
                              std::fabs(static_cast<double>(r[i]) - want_r)});
        }
        CHECK(worst < 1e-6);
        if (mix == 0.0f) {
            CHECK(l == in_l); // the input, exactly
        }
        if (mix == 1.0f) {
            CHECK(l == wet_l);
        }
    }
    // The effect alone takes the level well down (so the blends above differ).
    double in_rms = 0.0;
    double wet_rms = 0.0;
    for (std::size_t i = 12000; i < in_l.size(); ++i) {
        in_rms += static_cast<double>(in_l[i]) * in_l[i];
        wet_rms += static_cast<double>(wet_l[i]) * wet_l[i];
    }
    CHECK(wet_rms < 0.25 * in_rms);
}

TEST_CASE("comp fx: KEY HPF filters the key only, -3 dB at its frequency", "[fx][comp]")
{
    EffectParams p = defaults();
    p.values[C::thresh] = -30.0f;
    p.values[C::ratio] = 4.0f;
    p.values[C::knee] = 0.0f;
    p.values[C::attack] = 0.1f;
    p.values[C::release] = 2000.0f; // holds the peak's reduction
    // The largest reduction over the second half second (the GR meter's
    // window: take_gr_meter).
    const auto gr_of = [&](double hz, float hpf) {
        EffectParams q = p;
        q.values[C::key_hpf] = hpf;
        auto e = prepared(q);
        auto l = sine(hz, 1.0f, 48000);
        for (std::size_t i = 0; i < 4800; ++i) { // faded in over 100 ms: no onset transient in the key
            l[i] *= static_cast<float>(0.5 - 0.5 * std::cos(pi * static_cast<double>(i) / 4800.0));
        }
        auto r = l;
        run(*e, l, r, 0, 24000);
        float max_db = 0.0f;
        float now_db = 0.0f;
        REQUIRE(e->take_gr_meter(max_db, now_db));
        run(*e, l, r, 24000);
        REQUIRE(e->take_gr_meter(max_db, now_db));
        return max_db;
    };
    // Without: 0.75 x 30 dB for a full-scale sine, whatever its frequency.
    const float plain = gr_of(50.0, C::hpf_off_hz);
    CHECK(plain == Catch::Approx(22.5f).margin(0.05f));
    CHECK(gr_of(2000.0, C::hpf_off_hz) == Catch::Approx(22.5f).margin(0.05f));
    // 500 Hz: a 50 Hz key is ~40 dB down (no reduction), 2 kHz passes.
    CHECK(gr_of(50.0, 500.0f) < 0.5f);
    CHECK(gr_of(2000.0, 500.0f) == Catch::Approx(22.5f).margin(0.2f));
    // At its frequency the key is 3 dB down: 0.75 x (30 - 3.01).
    const float at_cut = gr_of(200.0, 200.0f);
    std::printf("comp fx: KEY HPF 200 Hz on a 200 Hz key: %.3f dB of reduction (plain %.3f)\n",
                static_cast<double>(at_cut), static_cast<double>(plain));
    CHECK(at_cut == Catch::Approx(0.75f * (30.0f - 3.0103f)).margin(0.1f));

    // The audio is not filtered: DC passes, and with the key's DC filtered
    // out there is no reduction (the output is the input).
    EffectParams q = p;
    q.values[C::release] = 20.0f;
    q.values[C::key_hpf] = 100.0f;
    auto e = prepared(q);
    std::vector<float> l(48000, 0.5f);
    std::vector<float> r(48000, 0.5f);
    run(*e, l, r);
    CHECK(e->gain_reduction_db() == 0.0f);
    CHECK(l.back() == 0.5f);
    CHECK(e->hpf_hz() == 100.0f);
    // OFF again: the DC is the key, 0.75 x 24 dB.
    q.values[C::key_hpf] = C::hpf_off_hz;
    e->set_params(q);
    CHECK(e->hpf_hz() == 0.0f);
    std::vector<float> l2(48000, 0.5f);
    std::vector<float> r2(48000, 0.5f);
    run(*e, l2, r2);
    CHECK(e->gain_reduction_db() == Catch::Approx(0.75f * (30.0f + db(0.5f))).margin(1e-3));
}

TEST_CASE("comp fx: a key handed in with set_key drives the detector for one call (issue #256's hook)", "[fx][comp]")
{
    EffectParams p = defaults();
    p.values[C::thresh] = -18.0f;
    p.values[C::ratio] = 4.0f;
    p.values[C::knee] = 0.0f;
    p.values[C::attack] = 0.1f;
    p.values[C::release] = 50.0f;
    auto e = prepared(p);
    // The input at -24 dBFS (below the threshold: no reduction of its own);
    // a 0 dBFS key: 0.75 x 18 = 13.5 dB on the input.
    const float x = std::pow(10.0f, -24.0f / 20.0f);
    std::vector<float> key(block, 1.0f);
    std::vector<float> key_r(block, -1.0f);
    std::vector<float> l(block, x);
    std::vector<float> r(block, x);
    for (int b = 0; b < 40; ++b) {
        std::fill(l.begin(), l.end(), x);
        std::fill(r.begin(), r.end(), x);
        e->set_key(key.data(), key_r.data());
        e->process(l.data(), r.data(), block);
    }
    CHECK(e->gain_reduction_db() == Catch::Approx(13.5f).margin(1e-3));
    CHECK(db(l.back() / x) == Catch::Approx(-13.5f).margin(1e-3));
    CHECK(r.back() == l.back());
    // A silent key: no reduction (the input alone is under the threshold too).
    std::vector<float> silent(block, 0.0f);
    for (int b = 0; b < 400; ++b) {
        e->set_key(silent.data(), silent.data());
        e->process(l.data(), r.data(), block);
    }
    CHECK(e->gain_reduction_db() < 0.01f);
    // The key is for one call: without set_key the input keys itself (SELF).
    std::vector<float> loud(block, 0.5f);
    std::vector<float> loud_r(block, 0.5f);
    e->set_key(key.data(), key_r.data());
    e->process(loud.data(), loud_r.data(), block);
    for (int b = 0; b < 400; ++b) {
        std::fill(loud.begin(), loud.end(), 0.5f);
        std::fill(loud_r.begin(), loud_r.end(), 0.5f);
        e->process(loud.data(), loud_r.data(), block);
    }
    CHECK(e->gain_reduction_db() == Catch::Approx(0.75f * (18.0f + db(0.5f))).margin(1e-3));
    // KEY HPF filters a handed-in key too: a DC key gives nothing.
    p.values[C::key_hpf] = 80.0f;
    e->set_params(p);
    for (int b = 0; b < 400; ++b) {
        std::fill(l.begin(), l.end(), x);
        std::fill(r.begin(), r.end(), x);
        e->set_key(key.data(), key.data());
        e->process(l.data(), r.data(), block);
    }
    CHECK(e->gain_reduction_db() < 0.01f);
    CHECK(l.back() == Catch::Approx(x).epsilon(1e-5));
}

TEST_CASE("comp fx: every parameter but KEY is modulatable in a chain", "[fx][comp][modulation]")
{
    EffectParams base = defaults();
    base.values[C::thresh] = -10.0f; // the peaks in the knee: every setting counts
    base.values[C::makeup] = 2.0f;
    base.values[C::key] = 0.0f;
    // A loud 60 Hz under noise: KEY HPF moving off OFF changes the key.
    auto in = sine(60.0, 0.5f, 24000);
    const auto n = noise(24000, 11, 0.1f);
    for (std::size_t i = 0; i < in.size(); ++i) {
        in[i] += n[i];
    }
    const auto render_chain = [&](std::size_t index, float sum) {
        pun::engine::FxChain chain(16, 0);
        pun::engine::FxScratch scratch;
        scratch.prepare(block);
        chain.prepare(rate, block, 960);
        REQUIRE(chain.set(0, EffectType::comp));
        for (std::size_t i = 0; i < pun::engine::effect_param_count; ++i) {
            REQUIRE(chain.set_param(0, i, base.values[i]));
        }
        std::vector<float> mod(pun::engine::fx_mod_size, 0.0f);
        mod[index] = sum;
        auto l = in;
        auto r = in;
        for (std::size_t at = 0; at < l.size(); at += 32) {
            (void)chain.process(l.data() + at, r.data() + at, 32, true, scratch, {}, mod.data());
        }
        return l;
    };
    const auto plain = render_chain(0, 0.0f);
    for (std::size_t i = 0; i < pun::engine::effect_param_count; ++i) {
        CAPTURE(i);
        const auto moved = render_chain(i, 0.3f);
        double diff = 0.0;
        for (std::size_t f = 12000; f < moved.size(); ++f) {
            diff = std::max(diff, std::fabs(static_cast<double>(moved[f]) - plain[f]));
        }
        if (i == C::key) {
            CHECK(diff == 0.0); // a choice: not modulated
        } else {
            CHECK(diff > 1e-3);
        }
    }
    // The Mix too (the chain's).
    const auto mixed = render_chain(pun::engine::track_fx_mix_param, -0.5f);
    CHECK(mixed != plain);
}

TEST_CASE("comp fx: the tail runs while it reduces, then rests", "[fx][comp]")
{
    EffectParams p = defaults();
    p.values[C::thresh] = -30.0f;
    p.values[C::release] = 100.0f;
    auto e = prepared(p);
    CHECK(e->tail_frames() == 0); // nothing to release
    std::vector<float> l(9600, 0.5f);
    std::vector<float> r(9600, 0.5f);
    run(*e, l, r);
    CHECK(e->tail_frames() == pun::engine::Effect::endless_tail);
    // Silence: silent out, the reduction releases until under the meter's floor.
    std::vector<float> s(block, 0.0f);
    std::vector<float> s_r(block, 0.0f);
    std::size_t frames = 0;
    while (e->tail_frames() != 0 && frames < 10 * 48000) {
        std::fill(s.begin(), s.end(), 0.0f);
        e->process(s.data(), s_r.data(), block);
        frames += block;
        for (const float v : s) {
            REQUIRE(v == 0.0f);
        }
    }
    std::printf("comp fx: released below %.2f dB in %zu frames (Release 100 ms)\n",
                static_cast<double>(pun::engine::comp_gr_meter_floor_db), frames);
    CHECK(e->tail_frames() == 0);
    CHECK(frames < 48000); // ~ 0.1 s x ln(18 / 0.01)
}

TEST_CASE("comp fx: copy_state_from continues identically", "[fx][comp]")
{
    EffectParams p = defaults();
    p.values[C::thresh] = -28.0f;
    p.values[C::key_hpf] = 150.0f;
    auto a = prepared(p);
    auto b = prepared(p);
    auto l = noise(9600 + 37, 2);
    auto r = noise(9600 + 37, 3);
    a->process(l.data(), r.data(), 37);
    p.values[C::thresh] = -20.0f; // ramping as the copy is taken
    a->set_params(p);
    b->set_params(p);
    a->process(l.data() + 37, r.data() + 37, 100);
    b->copy_state_from(*a);
    auto l2 = l;
    auto r2 = r;
    run(*a, l, r, 137);
    run(*b, l2, r2, 137);
    CHECK(l == l2);
    CHECK(r == r2);
}

TEST_CASE("comp fx: in a track's chain, its gain reduction is posted for the slot meter", "[fx][comp][engine][meters]")
{
    auto engine = dc_engine(0.25f);
    std::vector<float> l;
    std::vector<float> r;
    render(*engine, l, r);
    const float dry = l[block / 2];
    REQUIRE(dry > 0.0f);

    REQUIRE(engine->set_track_fx(0, 2, EffectType::comp));
    REQUIRE(engine->set_track_fx_param(0, 2, C::thresh, -40.0f));
    REQUIRE(engine->set_track_fx_param(0, 2, C::knee, 0.0f));
    REQUIRE(engine->set_track_fx_param(0, 2, C::attack, 1.0f));
    const auto status = engine->track_fx(0);
    CHECK(status.slots[2].type == EffectType::comp);
    CHECK(status.slots[2].mix == 1.0f);
    CHECK(status.slots[2].params.values[C::release] == 120.0f);
    std::vector<MeterEvent> meters;
    for (int b = 0; b < 400; ++b) {
        render(*engine, l, r, &meters);
    }
    // The reduction heard (the slot's input is the bus before the channel:
    // its level is the DC's, 0.75 x (level + 40) dB once settled).
    const float want = -db(l[block / 2] / dry);
    CHECK(want > 10.0f);
    std::size_t grs = 0;
    float last = 0.0f;
    for (const MeterEvent& m : meters) {
        if (m.is_fx_gr()) {
            CHECK_FALSE(m.is_fx_slot());
            CHECK_FALSE(m.is_compressor_gr());
            CHECK(m.fx_gr_slot() == 2);
            CHECK(m.slot == MeterEvent::fx_gr(2));
            ++grs;
            last = m.right;
        }
    }
    std::printf("comp fx: %zu GR meter events, the last %.3f dB (want %.3f)\n", grs, static_cast<double>(last),
                static_cast<double>(want));
    CHECK(grs > 20);
    CHECK(last == Catch::Approx(want).margin(0.02f));

    // OFF: one 0 / 0, then nothing.
    REQUIRE(engine->set_track_fx_on(0, 2, false));
    meters.clear();
    for (int b = 0; b < 400; ++b) {
        render(*engine, l, r, &meters);
    }
    std::vector<MeterEvent> grs_off;
    for (const MeterEvent& m : meters) {
        if (m.is_fx_gr()) {
            grs_off.push_back(m);
        }
    }
    REQUIRE_FALSE(grs_off.empty());
    CHECK(grs_off.back().left == 0.0f);
    CHECK(grs_off.back().right == 0.0f);
    CHECK(l[block / 2] == Catch::Approx(dry).epsilon(1e-6)); // OFF: the input
    std::size_t zeros = 0;
    for (const MeterEvent& m : grs_off) {
        zeros += m.left == 0.0f ? 1 : 0;
    }
    CHECK(zeros == 1);
}

TEST_CASE("comp fx: moving in every slot doesn't allocate or lock on the audio thread",
          "[fx][comp][engine][realtime][rt-guard]")
{
    if constexpr (pun::engine::audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        EngineConfig config = manual_config();
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        engine.prepare(rate, block);
        for (std::size_t t = 0; t < engine.track_count(); ++t) {
            engine.publish(t, pun::test::sampler_snapshot(pun::test::dc_sample(0.2f, 96000), 60,
                                                          pun::test::instant_envelope()));
            REQUIRE(engine.push_command(Command::make_note_on(60, 1.0f, 0, static_cast<std::uint8_t>(t))));
            for (std::size_t s = 0; s < pun::engine::fx_slot_count; ++s) {
                REQUIRE(engine.set_track_fx(t, s, EffectType::comp));
                REQUIRE(engine.set_track_fx_param(t, s, C::thresh, -40.0f + static_cast<float>(s)));
                REQUIRE(engine.set_track_fx_param(t, s, C::key_hpf, s % 2 == 0 ? 20.0f : 120.0f));
            }
        }
        std::vector<float> l;
        std::vector<float> r;
        for (int round = 0; round < 40; ++round) {
            for (std::size_t t = 0; t < engine.track_count(); ++t) {
                const auto k = static_cast<std::size_t>(round * 5 + static_cast<int>(t) * 3);
                const std::size_t param = k % pun::engine::effect_param_count;
                float v = static_cast<float>(k % 17); // KEY: SELF .. T16
                if (const auto* spec = pun::engine::effect_mod_spec(EffectType::comp, param)) {
                    v = spec->min + (spec->max - spec->min) * static_cast<float>(k % 7) / 6.0f;
                }
                (void)engine.set_track_fx_param(t, k % pun::engine::fx_slot_count, param, v);
                (void)engine.set_track_fx_mix(t, (k + 1) % pun::engine::fx_slot_count,
                                              static_cast<float>(k % 3) * 0.5f);
                (void)engine.set_track_fx_on(t, (k + 2) % pun::engine::fx_slot_count, k % 5 != 0);
                if (k % 7 == 0) {
                    (void)engine.move_track_fx(t, k % 3, 1);
                }
            }
            for (int b = 0; b < 3; ++b) {
                render(engine, l, r); // the GR meters are taken and posted too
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
