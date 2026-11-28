// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Modulation: the track compressor, the returns and the master targets
// (issue #116, ADR 0135, 0136, 0144). Every continuous parameter of the
// track compressor (per track), the return DELAY and REVERB and both Return
// levels, the master COMP and LIMIT (Ceiling, Release) and the master
// Level. Each processor runs once per 32-frame sub-block with the sums while
// they move, through its own smoothing.
//
// The renders are offline, a MACRO as the source: a constant macro must
// render exactly as the parameter set to the value it gives (each processor
// is set up after prepare(), so both renders pick their values up the same
// way at the first block).

#include "support/offline_render.hpp"
#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/master_limiter.hpp>
#include <pun/engine/mod_matrix.hpp>
#include <pun/engine/mod_params.hpp>
#include <pun/engine/return_delay.hpp>
#include <pun/engine/return_reverb.hpp>
#include <pun/engine/track_compressor.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <string>
#include <limits>
#include <vector>

using Catch::Approx;
using pun::engine::Command;
using pun::engine::comp_mod_spec;
using pun::engine::comp_param_info;
using pun::engine::CompParam;
using pun::engine::delay_mod_spec;
using pun::engine::delay_param_info;
using pun::engine::DelayParam;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::Event;
using pun::engine::limit_mod_spec;
using pun::engine::limit_param_info;
using pun::engine::LimitParam;
using pun::engine::MacroSetting;
using pun::engine::master_address;
using pun::engine::master_comp_slot;
using pun::engine::master_level_slot;
using pun::engine::master_level_spec;
using pun::engine::master_limit_slot;
using pun::engine::mod_from_unit;
using pun::engine::mod_to_unit;
using pun::engine::ModAddress;
using pun::engine::ModAssignment;
using pun::engine::ModCurve;
using pun::engine::ModDomain;
using pun::engine::ModParamIndex;
using pun::engine::ModParamSpec;
using pun::engine::ModPolarity;
using pun::engine::ModResult;
using pun::engine::ModType;
using pun::engine::ModulatorSettings;
using pun::engine::return_address;
using pun::engine::return_level_param;
using pun::engine::return_level_spec;
using pun::engine::reverb_mod_spec;
using pun::engine::reverb_param_info;
using pun::engine::ReverbParam;
using pun::engine::track_comp_address;
using pun::test::AudioBuffer;
using pun::test::BlockSizes;
using pun::test::OfflineRenderOptions;

namespace {

constexpr double rate = 48000.0;

EngineConfig manual_config()
{
    EngineConfig config = pun::test::manual_pitch_cache({}, 0);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    return config;
}

// A MACRO at `value` that jumps (no smoothing).
ModulatorSettings macro(float value)
{
    ModulatorSettings s = pun::engine::default_modulator_settings(ModType::macro);
    s.values[static_cast<std::size_t>(MacroSetting::value)] = value;
    s.values[static_cast<std::size_t>(MacroSetting::smoothing_ms)] = 0.0f;
    return s;
}

ModAssignment assign(std::uint8_t m, ModAddress target, float depth)
{
    ModAssignment a;
    a.modulator = m;
    a.target = target;
    a.from = 0.0f;
    a.to = depth;
    return a;
}

// What a UNI source at 1 with `depth` makes of `base`.
float moved(const ModParamSpec& spec, float base, float depth)
{
    return mod_from_unit(spec, std::clamp(mod_to_unit(spec, base) + depth, 0.0f, 1.0f));
}

pun::engine::AmpEnvelopeSettings short_envelope()
{
    pun::engine::AmpEnvelopeSettings amp;
    amp.attack_seconds = 0.001;
    amp.decay_seconds = 0.0;
    amp.sustain_level = 1.0f;
    amp.release_seconds = 0.002;
    return amp;
}

std::size_t idx(CompParam p)
{
    return static_cast<std::size_t>(p);
}
std::size_t idx(DelayParam p)
{
    return static_cast<std::size_t>(p);
}
std::size_t idx(ReverbParam p)
{
    return static_cast<std::size_t>(p);
}
std::size_t idx(LimitParam p)
{
    return static_cast<std::size_t>(p);
}

struct Run {
    std::function<void(Engine&)> setup; // after prepare(), before the macro and the assignments
    std::vector<ModAssignment> assignments;
    float macro_value = 1.0f;
    bool macro = false;
    bool limiter = false; // off: MAIN bit-exact
    std::int64_t frames = 9600;
    std::int64_t note_at = 0;
    std::int64_t note_off = -1; // < 0: held
    BlockSizes blocks = BlockSizes::fixed(128);
    std::function<void(Engine&)> check; // after the render
};

AudioBuffer play(const Run& run)
{
    Engine engine(manual_config());
    engine.set_master_limit_on(run.limiter);
    engine.prepare(rate, 512);
    pun::test::publish_a440(engine, short_envelope());
    if (run.setup) {
        run.setup(engine);
    }
    if (run.macro) {
        REQUIRE(engine.set_modulator(0, macro(run.macro_value)) == ModResult::ok);
    }
    for (const ModAssignment& a : run.assignments) {
        REQUIRE(engine.assign_modulation(a) == ModResult::ok);
    }
    OfflineRenderOptions o;
    o.blocks = run.blocks;
    o.script.push_back({run.note_at, Command::make_note_on(69, 1.0f, 0, 0)});
    if (run.note_off >= 0) {
        o.script.push_back({run.note_off, Command::make_note_off(69, 0, 0)});
    }
    AudioBuffer out = pun::test::render_offline(engine, run.frames, o);
    if (run.check) {
        run.check(engine);
    }
    return out;
}

// Where two renders first differ, and by how much at most (for the report).
std::string difference(const AudioBuffer& a, const AudioBuffer& b)
{
    std::size_t first = a.channels[0].size();
    float most = 0.0f;
    for (std::size_t c = 0; c < 2; ++c) {
        for (std::size_t i = 0; i < std::min(a.channels[c].size(), b.channels[c].size()); ++i) {
            const float d = std::abs(a.channels[c][i] - b.channels[c][i]);
            if (d > 0.0f) {
                first = std::min(first, i);
                most = std::max(most, d);
            }
        }
    }
    return "first difference at " + std::to_string(first) + ", largest " + std::to_string(most);
}

float max_diff(const AudioBuffer& a, const AudioBuffer& b)
{
    float d = 0.0f;
    for (std::size_t c = 0; c < 2; ++c) {
        for (std::size_t i = 0; i < std::min(a.channels[c].size(), b.channels[c].size()); ++i) {
            d = std::max(d, std::abs(a.channels[c][i] - b.channels[c][i]));
        }
    }
    return d;
}

bool identical(const AudioBuffer& a, const AudioBuffer& b)
{
    return a.channels[0] == b.channels[0] && a.channels[1] == b.channels[1];
}

float rms_of(const AudioBuffer& b, std::size_t from, std::size_t to)
{
    double sum = 0.0;
    for (std::size_t i = from; i < to; ++i) {
        sum += static_cast<double>(b.channels[0][i]) * b.channels[0][i] +
               static_cast<double>(b.channels[1][i]) * b.channels[1][i];
    }
    return static_cast<float>(std::sqrt(sum / static_cast<double>(2 * (to - from))));
}

float peak_of(const AudioBuffer& b, std::size_t from, std::size_t to)
{
    float p = 0.0f;
    for (std::size_t c = 0; c < 2; ++c) {
        for (std::size_t i = from; i < to; ++i) {
            p = std::max(p, std::abs(b.channels[c][i]));
        }
    }
    return p;
}

// Track 0 into return `ret` (0 dB, POST), the dry track still on MAIN.
void send_to(Engine& e, std::size_t ret)
{
    REQUIRE(e.set_track_send(0, ret, 0.0f));
}

// At 32-frame blocks a sub-block is a block: the modulated and the set
// renders run the processors in the same calls, exactly alike. At larger
// blocks the modulated one runs them per sub-block, the set one once per
// block: alike within float rounding (a ramp ending inside a block is
// evaluated as a ramp to its end there; ADR 0144).
const BlockSizes layouts[] = {BlockSizes::fixed(32), BlockSizes::fixed(128), BlockSizes::random(1, 512, 5)};

// For one target: a constant macro renders exactly as the parameter set to
// the value it gives (at both block layouts); returns the modulated render
// (fixed 128) and the base one, for "heard" checks.
struct Pair {
    AudioBuffer base;
    AudioBuffer modulated;
};
Pair as_set(Run run, ModAddress target, float depth, const std::function<void(Engine&)>& set_value,
           float tolerance = 1e-6f)
{
    Pair p;
    for (const BlockSizes& blocks : layouts) {
        Run mod = run;
        mod.blocks = blocks;
        mod.macro = true;
        mod.assignments = {assign(0, target, depth)};
        Run ref = run;
        ref.blocks = blocks;
        const auto setup = run.setup;
        ref.setup = [setup, set_value](Engine& e) {
            if (setup) {
                setup(e);
            }
            set_value(e);
        };
        const AudioBuffer m = play(mod);
        const AudioBuffer r = play(ref);
        INFO("target " << int(target.domain) << "/" << int(target.slot) << "/" << int(target.param) << ", "
             << difference(m, r));
        if (&blocks == &layouts[0]) {
            CHECK(identical(m, r));
        } else {
            CHECK(max_diff(m, r) <= tolerance);
        }
        if (&blocks == &layouts[1]) {
            p.modulated = m;
            p.base = play(run);
        }
    }
    return p;
}

} // namespace

TEST_CASE("modulation master: the registry addresses the track compressor, the returns and the master",
          "[modulation][master]")
{
    const ModParamIndex index(16);
    // The track compressor: all six parameters, per track.
    for (std::size_t t = 0; t < 16; ++t) {
        for (std::size_t p = 0; p < pun::engine::comp_param_count; ++p) {
            CHECK(index.index(track_comp_address(t, p)) == index.track_comp(t, p));
        }
    }
    CHECK_FALSE(index.valid(track_comp_address(16, 0)));
    CHECK_FALSE(index.valid(track_comp_address(0, 6)));
    CHECK_FALSE(index.valid(ModAddress{ModDomain::track_comp, 0, 1, 0}));
    // The returns: DELAY's FREE time, Fdbk, HP, LP and Mix; REVERB's Size,
    // Decay, Pre, Damp and Width; both Levels. Not the choices and switches.
    const std::size_t delay_targets[] = {idx(DelayParam::free_ms), idx(DelayParam::feedback), idx(DelayParam::hp_hz),
                                         idx(DelayParam::lp_hz), idx(DelayParam::mix), return_level_param};
    const std::size_t reverb_targets[] = {idx(ReverbParam::size),  idx(ReverbParam::decay), idx(ReverbParam::pre_delay),
                                          idx(ReverbParam::damp),  idx(ReverbParam::width), return_level_param};
    for (std::size_t p = 0; p <= return_level_param; ++p) {
        const bool d = std::find(std::begin(delay_targets), std::end(delay_targets), p) != std::end(delay_targets);
        const bool r = std::find(std::begin(reverb_targets), std::end(reverb_targets), p) != std::end(reverb_targets);
        CHECK(index.valid(return_address(0, p)) == d);
        CHECK(index.valid(return_address(1, p)) == r);
        if (d) {
            CHECK(index.index(return_address(0, p)) == index.returns(0, p));
        }
        if (r) {
            CHECK(index.index(return_address(1, p)) == index.returns(1, p));
        }
    }
    CHECK_FALSE(index.valid(return_address(2, 0)));
    CHECK_FALSE(index.valid(ModAddress{ModDomain::returns, 1, 0, 3})); // global: track 0 only
    // The master: COMP's six, LIMIT's Ceiling and Release (not Lookahead),
    // the Level.
    for (std::size_t p = 0; p < 6; ++p) {
        CHECK(index.index(master_address(master_comp_slot, p)) == index.master(master_comp_slot, p));
    }
    CHECK(index.valid(master_address(master_limit_slot, idx(LimitParam::ceiling))));
    CHECK(index.valid(master_address(master_limit_slot, idx(LimitParam::release))));
    CHECK_FALSE(index.valid(master_address(master_limit_slot, idx(LimitParam::lookahead))));
    CHECK(index.index(master_address(master_level_slot, 0)) == index.master(master_level_slot, 0));
    CHECK_FALSE(index.valid(master_address(master_level_slot, 1)));
    CHECK_FALSE(index.valid(master_address(3, 0)));

    // Every valid address has its own dense index.
    std::vector<bool> seen(index.size(), false);
    const auto mark = [&](const ModAddress& a) {
        const std::size_t i = index.index(a);
        REQUIRE(i < index.size());
        CHECK_FALSE(seen[i]);
        seen[i] = true;
    };
    for (std::size_t t = 0; t < 16; ++t) {
        for (std::size_t p = 0; p < 6; ++p) {
            mark(track_comp_address(t, p));
        }
    }
    for (const std::size_t p : delay_targets) {
        mark(return_address(0, p));
    }
    for (const std::size_t p : reverb_targets) {
        mark(return_address(1, p));
    }
    for (std::size_t p = 0; p < 6; ++p) {
        mark(master_address(master_comp_slot, p));
    }
    mark(master_address(master_limit_slot, 0));
    mark(master_address(master_limit_slot, 1));
    mark(master_address(master_level_slot, 0));

    // The specs span the parameters' own ranges (the tiles'), with the
    // tiles' curves.
    for (std::size_t p = 0; p < pun::engine::comp_param_count; ++p) {
        const ModParamSpec* s = comp_mod_spec(p);
        REQUIRE(s != nullptr);
        CHECK(s->min == comp_param_info(static_cast<CompParam>(p)).min);
        CHECK(s->max == comp_param_info(static_cast<CompParam>(p)).max);
    }
    CHECK(comp_mod_spec(idx(CompParam::ratio))->curve == ModCurve::log);
    CHECK(comp_mod_spec(idx(CompParam::attack))->curve == ModCurve::log);
    CHECK(comp_mod_spec(idx(CompParam::release))->curve == ModCurve::log);
    CHECK(comp_mod_spec(idx(CompParam::threshold))->curve == ModCurve::linear);
    for (const std::size_t p : delay_targets) {
        if (p != return_level_param) {
            CHECK(delay_mod_spec(p)->min == delay_param_info(static_cast<DelayParam>(p)).min);
            CHECK(delay_mod_spec(p)->max == delay_param_info(static_cast<DelayParam>(p)).max);
        }
    }
    for (const std::size_t p : reverb_targets) {
        if (p != return_level_param) {
            CHECK(reverb_mod_spec(p)->min == reverb_param_info(static_cast<ReverbParam>(p)).min);
            CHECK(reverb_mod_spec(p)->max == reverb_param_info(static_cast<ReverbParam>(p)).max);
        }
    }
    CHECK(delay_mod_spec(idx(DelayParam::division)) == nullptr);
    CHECK(reverb_mod_spec(idx(ReverbParam::freeze)) == nullptr);
    CHECK(delay_mod_spec(idx(DelayParam::free_ms))->curve == ModCurve::log);
    CHECK(reverb_mod_spec(idx(ReverbParam::decay))->curve == ModCurve::log);
    for (std::size_t p = 0; p < 2; ++p) {
        CHECK(limit_mod_spec(p)->min == limit_param_info(static_cast<LimitParam>(p)).min);
        CHECK(limit_mod_spec(p)->max == limit_param_info(static_cast<LimitParam>(p)).max);
    }
    CHECK(limit_mod_spec(idx(LimitParam::lookahead)) == nullptr);
    CHECK(return_level_spec.min == -60.0f);
    CHECK(return_level_spec.max == 6.0f);
    CHECK(master_level_spec.max == 0.0f);
    CHECK(mod_from_unit(master_level_spec, 0.0f) == -std::numeric_limits<float>::infinity());
}

TEST_CASE("modulation master: a macro moves a track compressor's threshold, as set and heard",
          "[modulation][master][engine]")
{
    Run run;
    run.setup = [](Engine& e) { REQUIRE(e.set_track_comp_on(0, true)); };
    const float value = moved(*comp_mod_spec(idx(CompParam::threshold)), -18.0f, -0.5f); // -48 dB
    CHECK(value == Approx(-48.0f));
    const Pair p = as_set(run, track_comp_address(0, idx(CompParam::threshold)), -0.5f,
                          [value](Engine& e) { REQUIRE(e.set_track_comp_param(0, CompParam::threshold, value)); });
    CHECK(rms_of(p.modulated, 4800, 9600) < 0.5f * rms_of(p.base, 4800, 9600));

    // The rest of its parameters, as set too: Ratio, Attack, Release, Makeup
    // and Knee.
    const CompParam others[] = {CompParam::ratio, CompParam::attack, CompParam::release, CompParam::makeup,
                                CompParam::knee};
    for (const CompParam c : others) {
        const float v = moved(*comp_mod_spec(idx(c)), comp_param_info(c).def, 0.3f);
        (void)as_set(run, track_comp_address(0, idx(c)), 0.3f,
                     [c, v](Engine& e) { REQUIRE(e.set_track_comp_param(0, c, v)); });
    }
}

TEST_CASE("modulation master: a macro moves the master COMP, as set and heard", "[modulation][master][engine]")
{
    Run run;
    run.setup = [](Engine& e) { e.set_master_comp_on(true); };
    const float value = moved(*comp_mod_spec(idx(CompParam::threshold)), -18.0f, -0.5f);
    const Pair p = as_set(run, master_address(master_comp_slot, idx(CompParam::threshold)), -0.5f,
                          [value](Engine& e) { REQUIRE(e.set_master_comp_param(CompParam::threshold, value)); });
    CHECK(rms_of(p.modulated, 4800, 9600) < 0.5f * rms_of(p.base, 4800, 9600));
    const float makeup = moved(*comp_mod_spec(idx(CompParam::makeup)), 0.0f, 0.25f); // +6 dB
    (void)as_set(run, master_address(master_comp_slot, idx(CompParam::makeup)), 0.25f,
                 [makeup](Engine& e) { REQUIRE(e.set_master_comp_param(CompParam::makeup, makeup)); });
}

TEST_CASE("modulation master: a macro moves the limiter's ceiling and release; the latency stays",
          "[modulation][master][engine]")
{
    Run run;
    run.limiter = true;
    std::uint32_t latency = 0;
    run.check = [&latency](Engine& e) { latency = e.output_latency(); };
    const AudioBuffer plain = play(run);
    const std::uint32_t plain_latency = latency;
    REQUIRE(plain_latency > 0);

    const float ceiling = moved(*limit_mod_spec(idx(LimitParam::ceiling)), -0.3f, -0.5f); // -6.3 dB
    CHECK(ceiling == Approx(-6.3f));
    const Pair p = as_set(run, master_address(master_limit_slot, idx(LimitParam::ceiling)), -0.5f,
                          [ceiling](Engine& e) { REQUIRE(e.set_master_limit_param(LimitParam::ceiling, ceiling)); });
    CHECK(latency == plain_latency);
    CHECK(peak_of(p.modulated, 4800, 9600) <= std::pow(10.0f, ceiling / 20.0f) * 1.0001f);
    CHECK(peak_of(p.base, 4800, 9600) > 0.9f * std::pow(10.0f, -0.3f / 20.0f));
    const float release = moved(*limit_mod_spec(idx(LimitParam::release)), 50.0f, 0.3f);
    (void)as_set(run, master_address(master_limit_slot, idx(LimitParam::release)), 0.3f,
                 [release](Engine& e) { REQUIRE(e.set_master_limit_param(LimitParam::release, release)); });
    CHECK(latency == plain_latency);
}

TEST_CASE("modulation master: a macro moves the master Level through the fader, as set and heard",
          "[modulation][master][engine]")
{
    Run run;
    const float level = moved(master_level_spec, 0.0f, -0.5f);
    CHECK(level == Approx(-30.0f));
    const Pair p = as_set(run, master_address(master_level_slot, 0), -0.5f,
                          [level](Engine& e) { REQUIRE(e.set_master_level_db(level)); });
    CHECK(rms_of(p.modulated, 4800, 9600) == Approx(rms_of(p.base, 4800, 9600) * std::pow(10.0f, -1.5f)).epsilon(1e-3));
}

TEST_CASE("modulation master: a macro moves a Return level, as set and heard", "[modulation][master][engine]")
{
    // Return A with its DELAY off passes the send as it is; the dry track
    // muted would cut the send, so the dry is at -inf and the send PRE.
    Run run;
    run.setup = [](Engine& e) {
        e.set_return_delay_on(false);
        send_to(e, 0);
        REQUIRE(e.set_track_send_tap(0, 0, pun::engine::SendTap::pre));
        REQUIRE(e.set_track_level(0, -std::numeric_limits<float>::infinity()));
    };
    const float level = moved(return_level_spec, 0.0f, -0.3f);
    const Pair p = as_set(run, return_address(0, return_level_param), -0.3f,
                          [level](Engine& e) { REQUIRE(e.set_return_level(0, level)); });
    REQUIRE(rms_of(p.base, 4800, 9600) > 0.01f);
    CHECK(rms_of(p.modulated, 4800, 9600) ==
          Approx(rms_of(p.base, 4800, 9600) * std::pow(10.0f, level / 20.0f)).epsilon(1e-3));
}

TEST_CASE("modulation master: a macro moves the DELAY's feedback and FREE time, as set and heard",
          "[modulation][master][engine]")
{
    Run run;
    run.frames = 48000;
    run.note_off = 2400; // 50 ms
    run.setup = [](Engine& e) {
        send_to(e, 0);
        REQUIRE(e.set_return_delay_param(DelayParam::time_mode, 1.0f)); // FREE
        REQUIRE(e.set_return_delay_param(DelayParam::free_ms, 100.0f));
    };
    // Feedback 0.35 up to about 0.83: the repeats ring much longer.
    const float fdbk = moved(*delay_mod_spec(idx(DelayParam::feedback)), 0.35f, 0.5f);
    const Pair f = as_set(run, return_address(0, idx(DelayParam::feedback)), 0.5f,
                          [fdbk](Engine& e) { REQUIRE(e.set_return_delay_param(DelayParam::feedback, fdbk)); });
    CHECK(rms_of(f.modulated, 24000, 48000) > 10.0f * rms_of(f.base, 24000, 48000));
    // FREE time 100 ms up to about 457 ms: the first repeat comes later.
    const float ms = moved(*delay_mod_spec(idx(DelayParam::free_ms)), 100.0f, 0.2f);
    CHECK(ms == Approx(457.0f).epsilon(0.01));
    const Pair t = as_set(run, return_address(0, idx(DelayParam::free_ms)), 0.2f,
                          [ms](Engine& e) { REQUIRE(e.set_return_delay_param(DelayParam::free_ms, ms)); });
    CHECK(rms_of(t.base, 4800, 7200) > 0.01f);
    CHECK(rms_of(t.modulated, 4800, 7200) < 0.01f * rms_of(t.base, 4800, 7200));
    CHECK(rms_of(t.modulated, 21936, 24336) > 0.01f);
    // HP, LP and Mix, as set.
    const DelayParam others[] = {DelayParam::hp_hz, DelayParam::lp_hz, DelayParam::mix};
    for (const DelayParam d : others) {
        const float v = moved(*delay_mod_spec(idx(d)), delay_param_info(d).def, -0.2f);
        (void)as_set(run, return_address(0, idx(d)), -0.2f,
                     [d, v](Engine& e) { REQUIRE(e.set_return_delay_param(d, v)); });
    }
}

TEST_CASE("modulation master: a macro moves the REVERB's decay and size, as set and heard",
          "[modulation][master][engine]")
{
    Run run;
    run.frames = 48000;
    // The note starts after a silent block: the REVERB, idle, takes the
    // modulated Size at once (no glide from the base), as the set one does.
    run.note_at = 1024;
    run.note_off = 3424;
    run.setup = [](Engine& e) { send_to(e, 1); };
    // Decay 2 s down to about 0.32 s: the tail is gone half a second on.
    const float decay = moved(*reverb_mod_spec(idx(ReverbParam::decay)), 2.0f, -0.4f);
    CHECK(decay == Approx(0.317f).epsilon(0.01));
    const Pair d = as_set(run, return_address(1, idx(ReverbParam::decay)), -0.4f,
                          [decay](Engine& e) { REQUIRE(e.set_return_reverb_param(ReverbParam::decay, decay)); });
    CHECK(rms_of(d.modulated, 24000, 48000) < 0.01f * rms_of(d.base, 24000, 48000));
    // Size, Pre, Damp and Width, as set.
    const ReverbParam others[] = {ReverbParam::size, ReverbParam::pre_delay, ReverbParam::damp, ReverbParam::width};
    for (const ReverbParam r : others) {
        const float v = moved(*reverb_mod_spec(idx(r)), reverb_param_info(r).def, -0.3f);
        (void)as_set(run, return_address(1, idx(r)), -0.3f,
                     [r, v](Engine& e) { REQUIRE(e.set_return_reverb_param(r, v)); });
    }
}

namespace {

// Every target of the three domains (track 0's compressor).
std::vector<ModAddress> every_target()
{
    std::vector<ModAddress> out;
    for (std::size_t p = 0; p < 6; ++p) {
        out.push_back(track_comp_address(0, p));
        out.push_back(master_address(master_comp_slot, p));
    }
    for (const std::size_t p : {3u, 4u, 5u, 6u, 7u, 10u}) {
        out.push_back(return_address(0, p));
    }
    for (const std::size_t p : {0u, 1u, 2u, 3u, 4u, 10u}) {
        out.push_back(return_address(1, p));
    }
    out.push_back(master_address(master_limit_slot, 0));
    out.push_back(master_address(master_limit_slot, 1));
    out.push_back(master_address(master_level_slot, 0));
    return out;
}

void everything_on(Engine& e)
{
    REQUIRE(e.set_track_comp_on(0, true));
    e.set_master_comp_on(true);
    send_to(e, 0);
    send_to(e, 1);
    REQUIRE(e.set_master_level_db(-3.0f));
}

} // namespace

TEST_CASE("modulation master: bit-identical without assignments and with assignments that add 0",
          "[modulation][master][engine]")
{
    for (const BlockSizes& blocks : layouts) {
        Run base;
        base.frames = 24000;
        base.note_off = 4800;
        base.limiter = true;
        base.blocks = blocks;
        base.setup = everything_on;
        const AudioBuffer plain = play(base);
        Run zero = base;
        zero.macro = true;
        zero.macro_value = 0.0f; // UNI at 0: every sum is 0
        for (const ModAddress& a : every_target()) {
            zero.assignments.push_back(assign(0, a, 0.7f));
        }
        CHECK(identical(play(zero), plain));
        // Another track's compressor, modulated: nothing here moves.
        Run other = base;
        other.macro = true;
        other.assignments = {assign(0, track_comp_address(3, 0), -0.5f)};
        CHECK(identical(play(other), plain));
        // And with them moving, the render differs.
        Run moving = base;
        moving.macro = true;
        moving.macro_value = 0.5f;
        moving.assignments = zero.assignments;
        CHECK_FALSE(identical(play(moving), plain));
    }
}

TEST_CASE("modulation master: an LFO on every target neither allocates nor locks; the latency stays",
          "[modulation][master][engine][realtime][rt-guard]")
{
    if constexpr (pun::engine::audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        EngineConfig config = manual_config();
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        engine.prepare(rate, 512);
        pun::test::publish_a440(engine, short_envelope());
        everything_on(engine);
        const std::uint32_t latency = engine.output_latency();
        ModulatorSettings lfo = pun::engine::default_modulator_settings(ModType::lfo);
        lfo.values[static_cast<std::size_t>(pun::engine::LfoSetting::rate_mode)] = 1.0f; // FREE
        lfo.values[static_cast<std::size_t>(pun::engine::LfoSetting::free_hz)] = 20.0f;
        REQUIRE(engine.set_modulator(1, lfo) == ModResult::ok);
        const std::vector<ModAddress> targets = every_target();
        for (int round = 0; round < 32; ++round) {
            const ModAddress& a = targets[static_cast<std::size_t>(round) % targets.size()];
            switch (round % 3) {
            case 0: REQUIRE(engine.assign_modulation(assign(1, a, 0.6f)) == ModResult::ok); break;
            case 1: REQUIRE(engine.set_modulator(0, macro(0.1f * static_cast<float>(round % 10))) == ModResult::ok);
                    REQUIRE(engine.assign_modulation(assign(0, a, -0.4f)) == ModResult::ok);
                    break;
            default: (void)engine.remove_modulation(1, targets[static_cast<std::size_t>(round / 2) % targets.size()], false);
                     break;
            }
            REQUIRE(engine.push_command(round % 3 == 2 ? Command::make_note_off(69, 0, 0)
                                                       : Command::make_note_on(69, 1.0f, 0, 0)));
            for (int b = 0; b < 3; ++b) {
                std::vector<float> l(512, 0.0f);
                std::vector<float> r(512, 0.0f);
                float* outputs[] = {l.data(), r.data()};
                engine.render(nullptr, 0, outputs, 2, round % 3 == 0 ? 512u : 77u);
                Event e{};
                while (engine.pop_event(e)) {
                }
                CHECK(engine.output_latency() == latency);
            }
        }
        CHECK(log.total() == 0);
    }
}
