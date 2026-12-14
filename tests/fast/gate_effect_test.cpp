// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// GATE, a TRACK FX (issue #335, ADR 0368, 0383): where it opens and closes,
// the hysteresis, the attack, hold and release times, RANGE, KEY (DRY, SELF,
// another track, also MUTED) and KEY HPF, a gated reverb, clicks, block
// sizes, the meter, the gate on a silent bus, and the audio thread.

#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/effect.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/fx_chain.hpp>
#include <pun/engine/gate_effect.hpp>
#include <pun/engine/mod_params.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <random>
#include <string>
#include <utility>
#include <vector>

using pun::engine::Command;
using pun::engine::EffectParams;
using pun::engine::EffectType;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::Event;
using pun::engine::EventType;
using pun::engine::FxChain;
using pun::engine::FxScratch;
using pun::engine::MeterEvent;

namespace {

using G = pun::engine::GateEffect;

constexpr double rate = 48000.0;
constexpr std::uint32_t block = 128;
constexpr double pi = 3.14159265358979323846;
constexpr std::size_t ms = 48; // frames

float amp(double db)
{
    return static_cast<float>(std::pow(10.0, db / 20.0));
}

double to_db(double x)
{
    return 20.0 * std::log10(x);
}

EffectParams params(float threshold, float attack, float hold, float release, float range,
                    int key = pun::engine::fx_key_self)
{
    EffectParams p = pun::engine::default_effect_params(EffectType::gate);
    p.values[G::threshold] = threshold;
    p.values[G::attack] = attack;
    p.values[G::hold] = hold;
    p.values[G::release] = release;
    p.values[G::range] = range;
    p.values[G::key] = static_cast<float>(key);
    return p;
}

std::unique_ptr<G> prepared(const EffectParams& p)
{
    auto e = std::make_unique<G>();
    e->prepare(rate, block);
    e->set_params(p);
    return e;
}

// The gain per frame while `key` (the same on both sides) keys `e`: a DC of
// 1 through it, in blocks.
std::vector<float> gains(G& e, const std::vector<float>& key)
{
    std::vector<float> l(key.size(), 1.0f);
    std::vector<float> r(key.size(), 1.0f);
    for (std::size_t at = 0; at < key.size(); at += block) {
        const auto n = static_cast<std::uint32_t>(std::min<std::size_t>(block, key.size() - at));
        e.set_key(key.data() + at, key.data() + at);
        e.process(l.data() + at, r.data() + at, n);
    }
    CHECK(l == r);
    return l;
}

void append(std::vector<float>& v, std::size_t frames, float value)
{
    v.insert(v.end(), frames, value);
}

std::vector<float> sine(double hz, float level, std::size_t frames)
{
    std::vector<float> s(frames);
    for (std::size_t i = 0; i < frames; ++i) {
        s[i] = level * static_cast<float>(std::sin(2.0 * pi * hz * static_cast<double>(i) / rate));
    }
    return s;
}

std::vector<float> noise(std::size_t frames, std::uint32_t seed, float level)
{
    std::mt19937 rng(seed);
    std::uniform_real_distribution<float> u(-level, level);
    std::vector<float> s(frames);
    for (float& v : s) {
        v = u(rng);
    }
    return s;
}

// Bursts of noise, each with a decay and a quiet gap.
std::vector<float> bursts(std::size_t frames, std::uint32_t seed)
{
    auto s = noise(frames, seed, 1.0f);
    for (std::size_t i = 0; i < frames; ++i) {
        const std::size_t at = i % 4801;
        s[i] *= at < 700 ? 0.5f : at < 2600 ? 0.5f * std::exp(-static_cast<float>(at - 700) / 300.0f) : 0.001f;
    }
    return s;
}

// The largest move from one frame to the next.
float largest_step(const std::vector<float>& v, std::size_t from = 0)
{
    float step = 0.0f;
    for (std::size_t i = from + 1; i < v.size(); ++i) {
        step = std::max(step, std::fabs(v[i] - v[i - 1]));
    }
    return step;
}

EngineConfig manual_config()
{
    EngineConfig config = pun::test::manual_pitch_cache({}, 12);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    return config;
}

std::unique_ptr<Engine> prepared_engine()
{
    auto engine = std::make_unique<Engine>(manual_config());
    engine->set_master_limit_on(false);
    engine->prepare(rate, block);
    return engine;
}

// One block; the slots' GR meter events of T1 go to `grs` (if given).
void render(Engine& engine, std::vector<float>& left, std::vector<float>& right,
            std::vector<MeterEvent>* grs = nullptr)
{
    left.assign(block, 0.0f);
    right.assign(block, 0.0f);
    float* outputs[] = {left.data(), right.data()};
    engine.render(outputs, 2, block);
    Event e{};
    while (engine.pop_event(e)) {
        if (grs != nullptr && e.type == EventType::meter && e.payload.meter.channel == 0 &&
            e.payload.meter.is_fx_gr()) {
            grs->push_back(e.payload.meter);
        }
    }
}

void publish_dc(Engine& engine, std::size_t track, float value, std::size_t frames)
{
    engine.publish(track, pun::test::sampler_snapshot(pun::test::dc_sample(value, frames), 60,
                                                      pun::test::instant_envelope()));
}

void play(Engine& engine, std::size_t track)
{
    REQUIRE(engine.push_command(Command::make_note_on(60, 1.0f, 0, static_cast<std::uint8_t>(track))));
}

void gate_on(Engine& engine, std::size_t track, std::size_t slot, const EffectParams& p)
{
    REQUIRE(engine.set_track_fx(track, slot, EffectType::gate));
    for (std::size_t i = 0; i < pun::engine::effect_param_count; ++i) {
        REQUIRE(engine.set_track_fx_param(track, slot, i, p.values[i]));
    }
}

// The GATE in `slot` of `track`: open, and its gain now.
std::pair<bool, double> gate_of(Engine& engine, std::size_t track, std::size_t slot)
{
    const auto u = engine.track_fx_chain(track)->unit(slot);
    REQUIRE(u != nullptr);
    const auto& g = static_cast<const G&>(*u->instance[u->live]);
    return {g.gate_open(), g.gain()};
}

// An LFO (M1) on parameter `param` of the effect in `slot` of `track`.
void modulate(Engine& engine, std::size_t track, std::size_t slot, std::size_t param, float depth)
{
    using namespace pun::engine;
    ModulatorSettings s = default_modulator_settings(ModType::lfo);
    s.values[static_cast<std::size_t>(LfoSetting::rate_mode)] = static_cast<float>(LfoRateMode::free);
    s.values[static_cast<std::size_t>(LfoSetting::free_hz)] = 5.0f;
    REQUIRE(engine.set_modulator(0, s) == ModResult::ok);
    ModAssignment a;
    a.modulator = 0;
    a.target = track_fx_address(track, slot, param);
    a.from = -depth;
    a.to = depth;
    REQUIRE(engine.assign_modulation(a) == ModResult::ok);
}

} // namespace

TEST_CASE("gate: type, defaults, ranges, KEY choices and modulation specs", "[fx][gate]")
{
    CHECK(static_cast<int>(EffectType::gate) == 12);
    CHECK(pun::engine::valid_effect_type(EffectType::gate));
    CHECK(std::string(pun::engine::effect_type_name(EffectType::gate)) == "GATE");
    CHECK(pun::engine::default_effect_mix(EffectType::gate) == 1.0f);
    const EffectParams p = pun::engine::default_effect_params(EffectType::gate);
    CHECK(p.values[G::threshold] == -30.0f);
    CHECK(p.values[G::attack] == 0.5f);
    CHECK(p.values[G::hold] == 120.0f);
    CHECK(p.values[G::release] == 60.0f);
    CHECK(p.values[G::range] == -80.0f);
    CHECK(p.values[G::key] == 17.0f);     // DRY
    CHECK(p.values[G::key_hpf] == 20.0f); // OFF
    auto made = pun::engine::make_effect(EffectType::gate);
    REQUIRE(made != nullptr);
    CHECK(dynamic_cast<G*>(made.get()) != nullptr);
    CHECK_FALSE(made->has_dry_path());
    CHECK(made->tail_frames() == 0);

    struct Spec {
        std::size_t index;
        float min;
        float max;
        pun::engine::ModCurve curve;
    };
    using pun::engine::ModCurve;
    const std::array<Spec, 6> specs{Spec{G::threshold, -80.0f, 0.0f, ModCurve::linear},
                                    Spec{G::attack, 0.1f, 50.0f, ModCurve::log},
                                    Spec{G::hold, 0.0f, 500.0f, ModCurve::linear},
                                    Spec{G::release, 5.0f, 2000.0f, ModCurve::log},
                                    Spec{G::range, -80.0f, 0.0f, ModCurve::linear},
                                    Spec{G::key_hpf, 20.0f, 500.0f, ModCurve::log}};
    for (const Spec& s : specs) {
        CAPTURE(s.index);
        const auto* spec = pun::engine::effect_mod_spec(EffectType::gate, s.index);
        REQUIRE(spec != nullptr);
        CHECK(spec->min == s.min);
        CHECK(spec->max == s.max);
        CHECK(spec->curve == s.curve);
    }
    CHECK(pun::engine::effect_mod_spec(EffectType::gate, G::key) == nullptr); // a choice
    CHECK(pun::engine::effect_mod_spec(EffectType::gate, 5) == nullptr);      // unused

    // KEY: rounded and clamped to SELF, T1..T16, DRY (COMP has no DRY).
    using pun::engine::effect_key_source;
    CHECK(effect_key_source(EffectType::gate, 2.6f) == 3);
    CHECK(effect_key_source(EffectType::gate, 40.0f) == pun::engine::fx_key_dry);
    CHECK(effect_key_source(EffectType::gate, -3.0f) == pun::engine::fx_key_self);
    CHECK(effect_key_source(EffectType::gate, std::nanf("")) == pun::engine::fx_key_self);
    CHECK(effect_key_source(EffectType::comp, 17.0f) == 16);
    CHECK(effect_key_source(EffectType::eq, 3.0f) == pun::engine::fx_key_self);
    auto e = prepared(p);
    CHECK(e->key_in_use() == pun::engine::fx_key_dry);
    EffectParams k = p;
    k.values[G::key] = 5.0f;
    k.values[G::key_hpf] = 9999.0f;
    e->set_params(k);
    CHECK(e->key_in_use() == 5);
    CHECK(e->hpf_hz() == 500.0f);
    k.values.fill(std::nanf("")); // NaN keeps the value
    e->set_params(k);
    CHECK(e->key_in_use() == 5);
    CHECK(e->hpf_hz() == 500.0f);
    e->reset();
    CHECK(e->hpf_hz() == 500.0f);
}

TEST_CASE("gate: out-of-range settings are clamped", "[fx][gate]")
{
    std::vector<float> key;
    append(key, 100 * ms, 0.5f);
    append(key, 3000 * ms, 0.0f);
    const auto same = [&](const EffectParams& wild, const EffectParams& clamped) {
        auto a = prepared(wild);
        auto b = prepared(clamped);
        CHECK(gains(*a, key) == gains(*b, key));
    };
    same(params(-200.0f, 0.0f, -10.0f, 0.0f, -200.0f), params(-80.0f, 0.1f, 0.0f, 5.0f, -80.0f));
    same(params(-20.0f, 900.0f, 9000.0f, 90000.0f, -10.0f), params(-20.0f, 50.0f, 500.0f, 2000.0f, -10.0f));
    same(params(20.0f, 1.0f, 1.0f, 10.0f, 12.0f), params(0.0f, 1.0f, 1.0f, 10.0f, 0.0f));
}

TEST_CASE("gate: opens at THRESHOLD, closes 4 dB below it, and doesn't chatter", "[fx][gate]")
{
    auto e = prepared(params(-30.0f, 0.1f, 0.0f, 5.0f, -80.0f));
    const auto at = [&](double level, std::size_t frames) {
        const std::vector<float> key(frames, amp(level));
        return gains(*e, key).back();
    };
    CHECK(at(-30.1, 100 * ms) == Catch::Approx(1e-4f)); // below: closed (RANGE)
    CHECK_FALSE(e->gate_open());
    CHECK(at(-29.9, 10 * ms) == 1.0f); // at THRESHOLD: open, the input as it is
    CHECK(e->gate_open());
    CHECK(at(-33.9, 500 * ms) == 1.0f);                 // inside the hysteresis: stays open
    CHECK(at(-34.1, 100 * ms) == Catch::Approx(1e-4f)); // below it: closes
    CHECK_FALSE(e->gate_open());
    CHECK(at(-30.1, 500 * ms) == Catch::Approx(1e-4f)); // and stays closed below THRESHOLD

    // Notes whose peaks hover +-1.5 dB around THRESHOLD, HOLD 0: one opening.
    for (const double hz : {60.0, 110.0, 1000.0}) {
        CAPTURE(hz);
        auto h = prepared(params(-30.0f, 0.1f, 0.0f, 5.0f, -80.0f));
        auto key = sine(hz, 1.0f, 48000);
        for (std::size_t i = 0; i < key.size(); ++i) {
            key[i] *= amp(-30.0 + 1.5 * std::sin(2.0 * pi * 7.0 * static_cast<double>(i) / rate));
        }
        int turns = 0;
        bool open = false;
        for (const float& k : key) {
            float l = 1.0f;
            float r = 1.0f;
            h->set_key(&k, &k);
            h->process(&l, &r, 1);
            turns += h->gate_open() != open ? 1 : 0;
            open = h->gate_open();
        }
        CHECK(turns == 1);
        CHECK(open);
    }

    // Stereo-linked: a loud right side opens both.
    auto s = prepared(params(-30.0f, 0.1f, 0.0f, 5.0f, -80.0f));
    std::vector<float> l(480, 0.001f);
    std::vector<float> r(480, 0.5f);
    s->process(l.data(), r.data(), 480);
    CHECK(l.back() == 0.001f);
    CHECK(r.back() == 0.5f);
}

TEST_CASE("gate: the attack, hold and release times as measured", "[fx][gate]")
{
    const std::array<std::array<float, 4>, 4> settings{{{0.5f, 120.0f, 60.0f, -80.0f},
                                                        {10.0f, 0.0f, 5.0f, -80.0f},
                                                        {50.0f, 500.0f, 2000.0f, -80.0f},
                                                        {0.1f, 33.0f, 400.0f, -20.0f}}};
    for (const auto& s : settings) {
        const float attack = s[0];
        const float hold = s[1];
        const float release = s[2];
        const float range = s[3];
        CAPTURE(attack, hold, release, range);
        auto e = prepared(params(-30.0f, attack, hold, release, range));
        const std::size_t on = 1000;
        const std::size_t off = on + 100 * ms;
        std::vector<float> key(on, 0.0f);
        append(key, off - on, 0.5f);
        append(key, 3000 * ms, 0.0f);
        const auto g = gains(*e, key);
        const float closed = amp(static_cast<double>(range));
        CHECK(g[on - 1] == Catch::Approx(closed));
        CHECK(g[on] > g[on - 1]); // on the key's first loud frame
        // The first frame from `from` on that `is`, in ms after it.
        const auto first = [&](std::size_t from, auto is) {
            std::size_t i = from;
            while (i < g.size() && !is(g[i])) {
                ++i;
            }
            return i - from;
        };
        const std::size_t attacked = first(on, [](float v) { return v == 1.0f; });
        const std::size_t held = first(off, [](float v) { return v < 1.0f; });
        const std::size_t falls = off + held;
        const std::size_t released = first(falls, [closed](float v) { return v <= closed * 1.00001f; });
        const auto in_ms = [](std::size_t frames) { return static_cast<double>(frames) / static_cast<double>(ms); };
        std::printf("gate: ATTACK %.1f -> %.3f ms, HOLD %.0f (+ 10) -> %.3f ms, RELEASE %.0f -> %.3f ms\n",
                    static_cast<double>(attack), in_ms(attacked), static_cast<double>(hold), in_ms(held),
                    static_cast<double>(release), in_ms(released));
        CHECK(in_ms(attacked) == Catch::Approx(attack).margin(0.05));
        CHECK(in_ms(held) == Catch::Approx(static_cast<double>(hold) + G::detector_ms).margin(0.05));
        CHECK(in_ms(released) == Catch::Approx(release).margin(0.05));
        // Half the release time: half of RANGE's dB.
        const std::size_t half = falls + released / 2;
        CHECK(to_db(static_cast<double>(g[half])) == Catch::Approx(static_cast<double>(range) * 0.5).margin(0.4));
        CHECK(g.back() == Catch::Approx(closed)); // RANGE, no further
    }
}

TEST_CASE("gate: a hit during HOLD or RELEASE carries on from the gain it has", "[fx][gate]")
{
    auto e = prepared(params(-30.0f, 5.0f, 20.0f, 100.0f, -80.0f));
    std::vector<float> key(480, 0.5f);
    append(key, 25 * ms, 0.0f); // in HOLD (10 + 20 ms)
    append(key, 1, 0.5f);
    append(key, 60 * ms, 0.0f); // 30 ms into the release
    append(key, 20 * ms, 0.5f);
    const auto g = gains(*e, key);
    const std::size_t second = 480 + 25 * ms;
    for (std::size_t i = 240; i < second + 30 * ms; ++i) { // the second hit started HOLD again
        REQUIRE(g[i] == 1.0f);
    }
    const std::size_t third = second + 1 + 60 * ms;
    CHECK(to_db(static_cast<double>(g[third - 1])) == Catch::Approx(-24.0).margin(0.2));
    CHECK(largest_step(g, third - 1) < 1.01f / (5.0f * static_cast<float>(ms)));
    CHECK(g.back() == 1.0f);
}

TEST_CASE("gate: RANGE is how far it closes; at 0 dB it never does; a new one is ramped to", "[fx][gate]")
{
    const std::vector<float> quiet(200 * ms, 0.0f);
    for (const float range : {-80.0f, -40.0f, -12.0f, -3.0f}) {
        auto e = prepared(params(-30.0f, 1.0f, 0.0f, 5.0f, range));
        CHECK(to_db(static_cast<double>(gains(*e, quiet).back())) == Catch::Approx(range).margin(0.001));
    }
    auto e = prepared(params(-30.0f, 1.0f, 0.0f, 5.0f, 0.0f));
    const auto x = noise(4800, 5, 0.01f); // under THRESHOLD
    auto l = x;
    auto r = x;
    e->process(l.data(), r.data(), 4800);
    CHECK(l == x); // bit for bit
    CHECK_FALSE(e->gate_open());

    // Closed, RANGE to -80, up to -6, to 0 and down again: no jump, and it arrives.
    float last = 1.0f;
    for (const float range : {-80.0f, -6.0f, 0.0f, -20.0f}) {
        CAPTURE(range);
        e->set_params(params(-30.0f, 1.0f, 0.0f, 100.0f, range));
        const auto g = gains(*e, quiet);
        CHECK(std::fabs(g.front() - last) < 0.01f);
        CHECK(largest_step(g) < 0.01f);
        CHECK(to_db(static_cast<double>(g.back())) == Catch::Approx(range).margin(0.001));
        last = g.back();
    }
}

TEST_CASE("gate: KEY HPF keeps lows from opening it", "[fx][gate]")
{
    const auto opened = [](double hz, float hpf) {
        EffectParams p = params(-30.0f, 0.1f, 0.0f, 5.0f, -80.0f);
        p.values[G::key_hpf] = hpf;
        auto e = prepared(p);
        const auto g = gains(*e, sine(hz, 0.3f, 24000));
        return *std::max_element(g.begin() + 4800, g.end()) == 1.0f;
    };
    CHECK(opened(50.0, 20.0f)); // OFF
    CHECK_FALSE(opened(50.0, 500.0f));
    CHECK(opened(2000.0, 500.0f));
}

TEST_CASE("gate: a fast attack adds no step beyond its own ramp", "[fx][gate]")
{
    for (const float attack : {0.1f, 0.5f, 5.0f}) {
        CAPTURE(attack);
        auto e = prepared(params(-30.0f, attack, 0.0f, 5.0f, -80.0f));
        const float level = 0.5f;
        const double hz = 100.0;
        // SELF: a tone, a gap, the tone again.
        auto l = sine(hz, level, 48000);
        std::fill(l.begin() + 12000, l.begin() + 24000, 0.0f);
        auto r = l;
        e->process(l.data(), r.data(), 48000);
        // It opens as the tone passes -30 dBFS, so the ramp meets it while it
        // is still low: per frame at most the tone's own slope, plus the
        // gain's step times the level reached by the end of the attack.
        const float slope = level * static_cast<float>(2.0 * pi * hz / rate);
        const float ramp_frames = attack * static_cast<float>(ms);
        const float reached = std::min(amp(-30.0) + slope * (ramp_frames + 2.0f), level);
        const float worst = largest_step(l);
        std::printf("gate: ATTACK %.1f ms, the largest step %.5f (the tone's own %.5f)\n", static_cast<double>(attack),
                    static_cast<double>(worst), static_cast<double>(slope));
        CHECK(worst <= slope + reached / ramp_frames);
        CHECK(worst < 0.02f);
    }
}

TEST_CASE("gate: the output doesn't depend on the block size", "[fx][gate]")
{
    const auto left = bursts(48000, 11);
    const auto right = bursts(48000, 12);
    for (const float hpf : {20.0f, 200.0f}) {
        CAPTURE(hpf);
        EffectParams p = params(-20.0f, 2.0f, 5.0f, 30.0f, -60.0f);
        p.values[G::key_hpf] = hpf;
        const auto run = [&](std::uint32_t step) {
            auto e = prepared(p);
            auto l = left;
            auto r = right;
            for (std::size_t at = 0; at < l.size(); at += step) {
                e->set_params(p);
                e->process(l.data() + at, r.data() + at,
                           static_cast<std::uint32_t>(std::min<std::size_t>(step, l.size() - at)));
            }
            return std::make_pair(std::move(l), std::move(r));
        };
        const auto whole = run(block);
        CHECK(whole.first != left);
        CHECK(run(1) == whole);
        CHECK(run(37) == whole);
        CHECK(run(512) == whole); // more than prepared for
    }

    // In a chain, KEY DRY, after an effect that turns the signal down.
    const auto chained = [&](std::uint32_t step) {
        FxChain chain(16, 0);
        FxScratch scratch;
        scratch.prepare(512);
        chain.prepare(rate, 512, 960);
        REQUIRE(chain.set(0, EffectType::pass_through));
        REQUIRE(chain.set_param(0, pun::engine::PassThroughEffect::gain, 0.1f));
        REQUIRE(chain.set(1, EffectType::gate));
        const EffectParams p = params(-20.0f, 2.0f, 5.0f, 30.0f, -60.0f, pun::engine::fx_key_dry);
        for (std::size_t i = 0; i < pun::engine::effect_param_count; ++i) {
            REQUIRE(chain.set_param(1, i, p.values[i]));
        }
        auto l = left;
        auto r = right;
        for (std::size_t at = 0; at < l.size(); at += step) {
            const auto n = static_cast<std::uint32_t>(std::min<std::size_t>(step, l.size() - at));
            (void)chain.process(l.data() + at, r.data() + at, n, true, scratch);
        }
        return l;
    };
    const auto a = chained(512);
    const auto b = chained(32);
    double worst = 0.0;
    float peak = 0.0f;
    for (std::size_t i = 0; i < a.size(); ++i) {
        worst = std::max(worst, std::fabs(static_cast<double>(a[i]) - static_cast<double>(b[i])));
        peak = std::max(peak, i > 4800 ? std::fabs(a[i]) : 0.0f);
    }
    CHECK(worst < 1e-6);
    CHECK(peak > 0.03f); // open on the bursts: the key is the chain's input, not the -26 dBFS at the slot
}

TEST_CASE("gate: a gated reverb: the tail is cut HOLD after the hit", "[fx][gate][reverb]")
{
    // A 30 ms hit into a REVERB (Mix 50%), alone and with a GATE at its
    // defaults (KEY DRY) in the next slot; then with the GATE's KEY on SELF.
    const std::size_t start = 4800;
    const std::size_t hit = 30 * ms;
    const auto run = [&](bool gate, int key) {
        FxChain chain(16, 0);
        FxScratch scratch;
        scratch.prepare(block);
        chain.prepare(rate, block, 960);
        REQUIRE(chain.set(0, EffectType::reverb));
        REQUIRE(chain.set_mix(0, 0.5f));
        if (gate) {
            REQUIRE(chain.set(1, EffectType::gate));
            REQUIRE(chain.set_param(1, G::key, static_cast<float>(key)));
        }
        std::vector<float> l(48000, 0.0f);
        const auto n = noise(hit, 3, 0.9f);
        std::copy(n.begin(), n.end(), l.begin() + static_cast<std::ptrdiff_t>(start));
        l[start + hit - 1] = 0.9f; // the last loud peak, exactly
        auto r = l;
        for (std::size_t at = 0; at + block <= l.size(); at += block) {
            const bool input = at + block > start && at < start + hit;
            (void)chain.process(l.data() + at, r.data() + at, block, input, scratch);
        }
        return l;
    };
    const auto rms = [](const std::vector<float>& v, std::size_t from, std::size_t to) {
        double sum = 0.0;
        for (std::size_t i = from; i < to; ++i) {
            sum += static_cast<double>(v[i]) * static_cast<double>(v[i]);
        }
        return std::sqrt(sum / static_cast<double>(to - from));
    };
    const auto open = run(false, 0);
    const auto dry = run(true, pun::engine::fx_key_dry);
    const auto self = run(true, pun::engine::fx_key_self);
    const std::size_t cut = start + hit + (10 + 120) * ms; // the detector and HOLD
    const std::size_t closed = cut + 60 * ms;              // RELEASE
    // From the attack's end to the cut: the reverb as it is.
    bool same = true;
    for (std::size_t i = start + 2 * ms; i + 1 < cut; ++i) {
        same = same && dry[i] == open[i];
    }
    CHECK(same);
    const double tail = rms(open, closed, closed + 100 * ms);
    const double gated = rms(dry, closed, closed + 100 * ms);
    const double self_keyed = rms(self, closed, closed + 100 * ms);
    std::printf("gate: the reverb's tail after the cut %.1f dB, gated %.1f dB, KEY SELF %.1f dB\n", to_db(tail),
                to_db(gated), to_db(self_keyed));
    CHECK(tail > 1e-3); // there is a tail to cut
    CHECK(to_db(gated / tail) == Catch::Approx(-80.0).margin(0.5));
    CHECK(self_keyed > 10.0 * gated); // SELF: the tail itself holds the gate open for longer
}

TEST_CASE("gate: KEY from another track opens it on the same block, also when that track is MUTED",
          "[fx][gate][key][engine]")
{
    for (const bool modulated : {false, true}) {
        CAPTURE(modulated);
        auto engine = prepared_engine();
        publish_dc(*engine, 0, 0.1f, 960000); // the pad on T1
        publish_dc(*engine, 3, 0.8f, 2400);   // the kick on T4, MUTED
        REQUIRE(engine->set_track_mute(3, true));
        gate_on(*engine, 0, 0, params(-16.0f, 0.1f, 20.0f, 20.0f, -80.0f, 4));
        if (modulated) { // sub-block by sub-block: each reads the key at its own frame
            modulate(*engine, 0, 0, G::threshold, 0.05f);
        }
        play(*engine, 0);
        std::vector<float> l;
        std::vector<float> r;
        for (int b = 0; b < 100; ++b) {
            render(*engine, l, r);
        }
        CHECK_FALSE(gate_of(*engine, 0, 0).first);
        const float quiet = l[block - 1];
        REQUIRE(quiet > 0.0f);
        play(*engine, 3);
        render(*engine, l, r);
        CHECK(gate_of(*engine, 0, 0).first);
        CHECK(l[block - 1] == Catch::Approx(quiet * 1e4f).epsilon(0.001));
        // The kick (50 ms) ends; 10 + 20 ms later the gate closes.
        for (int b = 0; b < 60; ++b) {
            render(*engine, l, r);
        }
        CHECK_FALSE(gate_of(*engine, 0, 0).first);
        CHECK(l[block - 1] == Catch::Approx(quiet).epsilon(0.001));
    }
}

TEST_CASE("gate: it follows its key while its own track is silent", "[fx][gate][key][engine]")
{
    auto engine = prepared_engine();
    publish_dc(*engine, 0, 0.1f, 4800); // the pad on T1
    publish_dc(*engine, 1, 0.8f, 480);  // a 10 ms kick on T2
    REQUIRE(engine->set_track_mute(1, true));
    gate_on(*engine, 0, 0, params(-16.0f, 50.0f, 400.0f, 20.0f, -80.0f, 2));
    std::vector<float> l;
    std::vector<float> r;
    for (int b = 0; b < 20; ++b) {
        render(*engine, l, r);
    }
    play(*engine, 1);
    for (int b = 0; b < 75; ++b) { // 200 ms: the pad silent, the gate open and holding
        render(*engine, l, r);
        REQUIRE(l[block - 1] == 0.0f);
    }
    CHECK(gate_of(*engine, 0, 0).first);
    play(*engine, 0);
    render(*engine, l, r);
    const float first = l[block - 1];
    for (int b = 0; b < 8; ++b) {
        render(*engine, l, r);
    }
    CHECK(first > 0.0f);
    CHECK(first == Catch::Approx(l[block - 1]).epsilon(1e-4)); // open from its first frames: no 50 ms attack
    for (int b = 0; b < 250; ++b) {                            // the pad silent again: it closes
        render(*engine, l, r);
    }
    CHECK_FALSE(gate_of(*engine, 0, 0).first);
    CHECK(gate_of(*engine, 0, 0).second == Catch::Approx(1e-4));
}

TEST_CASE("gate: the meter: its reduction, and open or closed, per slot", "[fx][gate][engine][meters]")
{
    auto engine = prepared_engine();
    publish_dc(*engine, 0, 0.8f, 24000);
    gate_on(*engine, 0, 2, params(-30.0f, 1.0f, 50.0f, 20.0f, -24.0f));
    std::vector<float> l;
    std::vector<float> r;
    std::vector<MeterEvent> grs;
    const auto run = [&](int blocks) {
        grs.clear();
        for (int b = 0; b < blocks; ++b) {
            render(*engine, l, r, &grs);
        }
    };
    run(100); // silent: closed
    REQUIRE(grs.size() > 5);
    CHECK(grs.back().fx_gr_slot() == 2);
    CHECK(grs.back().left == Catch::Approx(24.0f).margin(0.01f));
    CHECK(grs.back().right == Catch::Approx(24.0f).margin(0.01f));
    CHECK_FALSE(grs.back().open);
    play(*engine, 0);
    run(100); // open: told once, then nothing until it closes
    REQUIRE_FALSE(grs.empty());
    CHECK(grs.size() < 4);
    CHECK(grs.back().left == 0.0f);
    CHECK(grs.back().right == 0.0f);
    CHECK(grs.back().open);
    run(150); // the note ends, the gate closes
    REQUIRE_FALSE(grs.empty());
    CHECK_FALSE(grs.back().open);
    CHECK(grs.back().right == Catch::Approx(24.0f).margin(0.01f));

    // RANGE 0 never reduces; open and closed are still told.
    REQUIRE(engine->set_track_fx_param(0, 2, G::range, 0.0f));
    run(100);
    play(*engine, 0);
    run(30);
    REQUIRE(grs.size() == 1);
    CHECK(grs.back().open);
    CHECK(grs.back().left == 0.0f);

    // OFF while open: closed, nothing reduced, once.
    REQUIRE(engine->set_track_fx_on(0, 2, false));
    run(60);
    REQUIRE(grs.size() == 1);
    CHECK_FALSE(grs.back().open);
    CHECK(grs.back().left == 0.0f);
}

TEST_CASE("gate: duplicating keeps settings and KEY; deleting the key track sets it back to SELF",
          "[fx][gate][key][engine]")
{
    auto engine = prepared_engine();
    publish_dc(*engine, 0, 0.1f, 48000);
    publish_dc(*engine, 2, 0.1f, 48000);
    const EffectParams p = params(-41.0f, 3.0f, 222.0f, 333.0f, -44.0f, 3);
    gate_on(*engine, 0, 0, p);
    REQUIRE(engine->track_fx_chain(0)->duplicate(0));
    CHECK(engine->track_fx(0).slots[1].params.values == p.values);
    REQUIRE(engine->set_track_fx_param(0, 1, G::key, static_cast<float>(pun::engine::fx_key_dry)));
    REQUIRE(engine->duplicate_track(0, 7).ok);
    const auto copy = engine->track_fx(7);
    CHECK(copy.slots[0].type == EffectType::gate);
    CHECK(copy.slots[0].params.values == p.values);
    CHECK(copy.slots[1].params.values[G::key] == 17.0f);
    REQUIRE(engine->reset_track(2));
    for (const std::size_t t : {std::size_t{0}, std::size_t{7}}) {
        CHECK(engine->track_fx(t).slots[0].params.values[G::key] == 0.0f);
        CHECK(engine->track_fx(t).slots[1].params.values[G::key] == 17.0f); // DRY stays
    }
}

TEST_CASE("gate: a copy of its state carries on as the original", "[fx][gate]")
{
    EffectParams p = params(-20.0f, 2.0f, 5.0f, 30.0f, -60.0f);
    p.values[G::key_hpf] = 150.0f;
    auto a = prepared(p);
    auto b = prepared(params(0.0f, 1.0f, 0.0f, 5.0f, -10.0f));
    auto l = bursts(9600, 2);
    auto r = bursts(9600, 3);
    a->process(l.data(), r.data(), 1000);
    p.values[G::range] = -30.0f; // ramping as the copy is taken
    a->set_params(p);
    a->process(l.data() + 1000, r.data() + 1000, 100);
    b->copy_state_from(*a);
    auto l2 = l;
    auto r2 = r;
    a->process(l.data() + 1100, r.data() + 1100, 8500);
    b->process(l2.data() + 1100, r2.data() + 1100, 8500);
    CHECK(l == l2);
    CHECK(r == r2);
}

TEST_CASE("gate: moving in every slot doesn't allocate or lock on the audio thread",
          "[fx][gate][engine][realtime][rt-guard]")
{
    if constexpr (pun::engine::audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        EngineConfig config = manual_config();
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        engine.prepare(rate, block);
        for (std::size_t t = 0; t < engine.track_count(); ++t) {
            publish_dc(engine, t, 0.2f, 4800);
            for (std::size_t s = 0; s < pun::engine::fx_slot_count; ++s) {
                REQUIRE(engine.set_track_fx(t, s, EffectType::gate));
                REQUIRE(engine.set_track_fx_param(t, s, G::key, static_cast<float>((t + s * 5) % 18)));
                REQUIRE(engine.set_track_fx_param(t, s, G::key_hpf, s % 2 == 0 ? 20.0f : 120.0f));
            }
        }
        modulate(engine, 1, 1, G::threshold, 0.3f); // that chain runs sub-block by sub-block
        std::vector<float> l;
        std::vector<float> r;
        for (int round = 0; round < 60; ++round) {
            for (std::size_t t = 0; t < engine.track_count(); ++t) {
                const auto k = static_cast<std::size_t>(round * 5 + static_cast<int>(t) * 3);
                const std::size_t param = k % pun::engine::effect_param_count;
                float v = static_cast<float>(k % 18); // KEY: SELF, T1..T16, DRY
                if (const auto* spec = pun::engine::effect_mod_spec(EffectType::gate, param)) {
                    v = spec->min + (spec->max - spec->min) * static_cast<float>(k % 7) / 6.0f;
                }
                (void)engine.set_track_fx_param(t, k % pun::engine::fx_slot_count, param, v);
                (void)engine.set_track_fx_mix(t, (k + 1) % pun::engine::fx_slot_count,
                                              static_cast<float>(k % 3) * 0.5f);
                (void)engine.set_track_fx_on(t, (k + 2) % pun::engine::fx_slot_count, k % 5 != 0);
                if (k % 7 == 0) {
                    (void)engine.move_track_fx(t, k % 3, 1);
                }
                if (k % 11 == 0) { // notes come and go: the chains sleep in between
                    REQUIRE(engine.push_command(Command::make_note_on(60, 1.0f, 17, static_cast<std::uint8_t>(t))));
                }
            }
            for (int b = 0; b < 3; ++b) {
                render(engine, l, r); // the meters are taken and posted too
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
