// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Modulation: the sound targets (issue #114, ADR 0135, 0136, 0142). Each
// track's filter (cutoff, reso, env), amp envelope (A, D, S, R), A/B
// balance and B offset, moved per 32-frame sub-block by the track's
// modulation block, which the engine works out once per track and the
// voices read as they render.
//
// The renders are offline, MAIN without the limiter (bit-exact), a MACRO as
// the source: a constant macro must render exactly as the zone set to the
// value it gives; each target is heard moving the way it should; A/D/R are
// read live by a stage in progress.

#include "support/offline_render.hpp"
#include "support/realtime_stress.hpp"
#include "support/signal_analysis.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/mod_matrix.hpp>
#include <pun/engine/mod_params.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

using Catch::Approx;
using pun::engine::AmpEnvelope;
using pun::engine::Command;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::Event;
using pun::engine::FilterType;
using pun::engine::MacroSetting;
using pun::engine::mod_from_unit;
using pun::engine::mod_to_unit;
using pun::engine::ModAddress;
using pun::engine::ModAssignment;
using pun::engine::ModDomain;
using pun::engine::ModParamIndex;
using pun::engine::ModPolarity;
using pun::engine::ModResult;
using pun::engine::ModType;
using pun::engine::ModulatorSettings;
using pun::engine::ProjectSnapshot;
using pun::engine::sound_address;
using pun::engine::sound_param_spec;
using pun::engine::SoundParam;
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

ModAssignment assign(std::uint8_t m, SoundParam p, float depth, std::size_t track = 0)
{
    ModAssignment a;
    a.modulator = m;
    a.target = sound_address(track, p);
    a.from = 0.0f;
    a.to = depth;
    return a;
}

// What a UNI source at 1 with `depth` makes of `base`.
float moved(SoundParam p, float base, float depth)
{
    const auto& spec = sound_param_spec(p);
    return mod_from_unit(spec, std::clamp(mod_to_unit(spec, base) + depth, 0.0f, 1.0f));
}

// A 1-second zone: A a 440 Hz sine, B a 660 Hz sine (both rooted at A4),
// LP filter, a full ADSR. Note 69 plays both at their roots (no cache).
std::unique_ptr<ProjectSnapshot> rich_zone()
{
    pun::engine::AmpEnvelopeSettings amp;
    amp.attack_seconds = 0.01;
    amp.decay_seconds = 0.05;
    amp.sustain_level = 0.6f;
    amp.release_seconds = 0.04;
    auto s = pun::test::sampler_snapshot(pun::test::sine_sample(440.0, rate, 1.0, 0.25), 69, amp);
    s->zone.b.sample = pun::test::sine_sample(660.0, rate, 1.0, 0.25);
    s->zone.b.root_key = 69;
    s->zone.balance = 0.3f;
    s->zone.filter.type = FilterType::low_pass;
    s->zone.filter.cutoff_hz = 1200.0;
    s->zone.filter.resonance = 0.3f;
    s->zone.filter.env_octaves = 1.5;
    s->zone.filter.envelope = {0.02, 0.08, 0.4f, 0.05}; // its own (ADR 0174)
    s->zone.filter.env_velocity = 0.5f;                // heard on the second note (velocity 0.7)
    return s;
}

struct Run {
    std::vector<ModAssignment> assignments;
    float macro_value = 1.0f;
    bool macro = false;
    std::int64_t frames = 9600;
    std::int64_t note_off = 4000; // < 0: held
    BlockSizes blocks = BlockSizes::fixed(128);
    std::uint8_t note = 69;
    std::int64_t note_at = 0;
    bool second = false; // a second note (76, live), mid-sub-block
};

AudioBuffer play(const ProjectSnapshot& zone, Run run)
{
    Engine engine(manual_config());
    engine.set_master_limit_on(false); // bit-exact MAIN
    engine.prepare(rate, 512);
    engine.publish(0, std::make_unique<ProjectSnapshot>(zone));
    if (run.macro) {
        REQUIRE(engine.set_modulator(0, macro(run.macro_value)) == ModResult::ok);
    }
    for (const ModAssignment& a : run.assignments) {
        REQUIRE(engine.assign_modulation(a) == ModResult::ok);
    }
    OfflineRenderOptions o;
    o.blocks = run.blocks;
    o.script.push_back({run.note_at, Command::make_note_on(run.note, 1.0f)});
    if (run.second) {
        o.script.push_back({run.note_at + 17, Command::make_note_on(76, 0.7f)});
    }
    if (run.note_off >= 0) {
        o.script.push_back({run.note_off, Command::make_note_off(run.note)});
        if (run.second) {
            o.script.push_back({run.note_off + 40, Command::make_note_off(76)});
        }
    }
    return pun::test::render_offline(engine, run.frames, o);
}

std::span<const float> window(const AudioBuffer& b, std::size_t from, std::size_t n)
{
    return std::span<const float>(b.channels[0]).subspan(from, n);
}

// The last non-zero frame + 1 of channel 0 (0: silent).
std::size_t sounding_frames(const AudioBuffer& b)
{
    const auto& c = b.channels[0];
    for (std::size_t i = c.size(); i > 0; --i) {
        if (c[i - 1] != 0.0f) {
            return i;
        }
    }
    return 0;
}

// The first frame of channel 0 at or above `level`.
std::size_t first_at(const AudioBuffer& b, float level)
{
    const auto& c = b.channels[0];
    for (std::size_t i = 0; i < c.size(); ++i) {
        if (c[i] >= level) {
            return i;
        }
    }
    return c.size();
}

} // namespace

TEST_CASE("modulation sound: the registry has the sound's thirty-two targets, the zone's (FM, VARI, the pitch envelope, SPEECH's WORDS and DIRECTION too) at A, B offset and B's oscillator at B",
          "[modulation][sound]")
{
    const ModParamIndex index(16);
    std::vector<bool> seen(index.size(), false);
    for (std::size_t t = 0; t < 16; ++t) {
        for (std::size_t p = 0; p < pun::engine::sound_param_count; ++p) {
            const auto param = static_cast<SoundParam>(p);
            const ModAddress a = sound_address(t, param);
            const std::size_t i = index.index(a);
            REQUIRE(i < index.size());
            CHECK_FALSE(seen[i]);
            seen[i] = true;
            CHECK(i == index.sound(t, param));
            // The other slot is not a target.
            ModAddress other = a;
            other.slot = a.slot == pun::engine::sound_slot_a ? pun::engine::sound_slot_b : pun::engine::sound_slot_a;
            CHECK_FALSE(index.valid(other));
        }
    }
    CHECK(sound_address(0, SoundParam::cutoff).slot == pun::engine::sound_slot_a);
    CHECK(sound_address(0, SoundParam::balance).slot == pun::engine::sound_slot_a);
    CHECK(sound_address(0, SoundParam::b_offset).slot == pun::engine::sound_slot_b);
    CHECK(index.valid(ModAddress{ModDomain::sound, 0, 0, 9})); // the filter envelope's Attack (ADR 0174)
    CHECK(index.valid(ModAddress{ModDomain::sound, 0, 0, 18})); // FM RATIO (ADR 0192)
    CHECK(index.valid(ModAddress{ModDomain::sound, 0, 0, 27})); // VARI (ADR 0340)
    CHECK(index.valid(ModAddress{ModDomain::sound, 0, 0, 28})); // the pitch envelope's AMOUNT (ADR 0367)
    CHECK(index.valid(ModAddress{ModDomain::sound, 0, 0, 29})); // and DECAY
    CHECK(sound_address(0, SoundParam::pitch_env).slot == pun::engine::sound_slot_a);
    CHECK(sound_address(0, SoundParam::pitch_decay).slot == pun::engine::sound_slot_a);
    CHECK(index.valid(ModAddress{ModDomain::sound, 0, 0, 30})); // SPEECH's WORDS (ADR 0434, issue #423)
    CHECK(index.valid(ModAddress{ModDomain::sound, 0, 0, 31})); // and DIRECTION
    CHECK_FALSE(index.valid(ModAddress{ModDomain::sound, 0, 0, 32}));
    CHECK(sound_address(0, SoundParam::b_cents).slot == pun::engine::sound_slot_b); // ADR 0191
    CHECK(sound_address(0, SoundParam::filter_vel).slot == pun::engine::sound_slot_a);
    CHECK(mod_from_unit(sound_param_spec(SoundParam::filter_decay), 0.5f) == Approx(std::sqrt(0.001 * 30.0)).epsilon(1e-5));
    CHECK(mod_from_unit(sound_param_spec(SoundParam::filter_vel), 0.25f) == Approx(0.25f));
    CHECK_FALSE(index.valid(ModAddress{ModDomain::sound, 0, 2, 0}));
    CHECK_FALSE(index.valid(sound_address(16, SoundParam::cutoff)));
    // Curves: cutoff and the times are log, the rest linear.
    CHECK(mod_from_unit(sound_param_spec(SoundParam::cutoff), 0.5f) == Approx(std::sqrt(20.0 * 20000.0)).epsilon(1e-5));
    CHECK(mod_from_unit(sound_param_spec(SoundParam::attack), 0.5f) == Approx(std::sqrt(0.001 * 30.0)).epsilon(1e-5));
    CHECK(mod_to_unit(sound_param_spec(SoundParam::release), 0.0f) == 0.0f); // 0 s: below the range
    CHECK(mod_from_unit(sound_param_spec(SoundParam::filter_env), 0.5f) == 0.0f);
    CHECK(mod_from_unit(sound_param_spec(SoundParam::b_offset), 0.25f) == -12.0f);
    CHECK(mod_from_unit(sound_param_spec(SoundParam::sustain), 0.3f) == Approx(0.3f));
    // Assigning: B offset at A, or cutoff at B, is refused.
    Engine engine(manual_config());
    ModAssignment wrong = assign(0, SoundParam::b_offset, 0.5f);
    wrong.target.slot = pun::engine::sound_slot_a;
    CHECK(engine.assign_modulation(wrong) == ModResult::invalid);
    wrong = assign(0, SoundParam::cutoff, 0.5f);
    wrong.target.slot = pun::engine::sound_slot_b;
    CHECK(engine.assign_modulation(wrong) == ModResult::invalid);
    CHECK(engine.assign_modulation(assign(0, SoundParam::b_offset, 0.5f)) == ModResult::ok);
}

TEST_CASE("modulation sound: a constant macro renders exactly as the zone set to the value it gives",
          "[modulation][sound][engine]")
{
    const auto zone = rich_zone();
    const SoundParam p = GENERATE(SoundParam::cutoff, SoundParam::resonance, SoundParam::filter_env,
                                  SoundParam::attack, SoundParam::decay, SoundParam::sustain, SoundParam::release,
                                  SoundParam::balance, SoundParam::filter_attack, SoundParam::filter_decay,
                                  SoundParam::filter_sustain, SoundParam::filter_release, SoundParam::filter_vel);
    const float depth = GENERATE(0.15f, -0.2f);
    CAPTURE(static_cast<int>(p), depth);
    ProjectSnapshot set = *zone;
    auto& z = set.zone;
    switch (p) {
    case SoundParam::cutoff: z.filter.cutoff_hz = moved(p, static_cast<float>(z.filter.cutoff_hz), depth); break;
    case SoundParam::resonance: z.filter.resonance = moved(p, z.filter.resonance, depth); break;
    case SoundParam::filter_env: z.filter.env_octaves = moved(p, static_cast<float>(z.filter.env_octaves), depth); break;
    case SoundParam::attack: z.amp.attack_seconds = moved(p, static_cast<float>(z.amp.attack_seconds), depth); break;
    case SoundParam::decay: z.amp.decay_seconds = moved(p, static_cast<float>(z.amp.decay_seconds), depth); break;
    case SoundParam::sustain: z.amp.sustain_level = moved(p, z.amp.sustain_level, depth); break;
    case SoundParam::release: z.amp.release_seconds = moved(p, static_cast<float>(z.amp.release_seconds), depth); break;
    case SoundParam::balance: z.balance = moved(p, z.balance, depth); break;
    case SoundParam::filter_attack:
        z.filter.envelope.attack_seconds = moved(p, static_cast<float>(z.filter.envelope.attack_seconds), depth);
        break;
    case SoundParam::filter_decay:
        z.filter.envelope.decay_seconds = moved(p, static_cast<float>(z.filter.envelope.decay_seconds), depth);
        break;
    case SoundParam::filter_sustain: z.filter.envelope.sustain_level = moved(p, z.filter.envelope.sustain_level, depth); break;
    case SoundParam::filter_release:
        z.filter.envelope.release_seconds = moved(p, static_cast<float>(z.filter.envelope.release_seconds), depth);
        break;
    case SoundParam::filter_vel: z.filter.env_velocity = moved(p, z.filter.env_velocity, depth); break;
    case SoundParam::b_offset: break;
    default: FAIL("not a param this case generates");
    }
    Run plain;
    plain.second = true;
    const AudioBuffer expected = play(set, plain);
    Run mod = plain;
    mod.macro = true;
    mod.assignments = {assign(0, p, depth)};
    const AudioBuffer got = play(*zone, mod);
    CHECK(got == expected);
    // And it differs from the zone's own sound (the target is heard).
    CHECK_FALSE(got == play(*zone, plain));
}

TEST_CASE("modulation sound: rendering is identical without assignments, or with ones that add nothing",
          "[modulation][sound][engine]")
{
    const auto zone = rich_zone();
    const auto blocks = GENERATE(128u, 77u);
    Run plain;
    plain.second = true;
    plain.blocks = BlockSizes::fixed(blocks);
    const AudioBuffer reference = play(*zone, plain);
    Run idle = plain; // a macro, no assignments
    idle.macro = true;
    CHECK(play(*zone, idle) == reference);
    Run zero = plain; // every sound target, from a UNI macro at 0
    zero.macro = true;
    zero.macro_value = 0.0f;
    for (std::size_t q = 0; q < pun::engine::sound_param_count; ++q) {
        zero.assignments.push_back(assign(0, static_cast<SoundParam>(q), 0.7f));
    }
    CHECK(play(*zone, zero) == reference);
    Run other = plain; // another track's sound
    other.macro = true;
    other.assignments = {assign(0, SoundParam::cutoff, 0.5f, 1), assign(0, SoundParam::attack, 0.5f, 1)};
    CHECK(play(*zone, other) == reference);
}

TEST_CASE("modulation sound: a constant macro renders the same however the render is split into blocks",
          "[modulation][sound][engine]")
{
    const auto zone = rich_zone();
    Run run;
    run.second = true;
    run.macro = true;
    run.macro_value = 0.8f;
    run.assignments = {assign(0, SoundParam::cutoff, 0.2f), assign(0, SoundParam::attack, 0.1f),
                       assign(0, SoundParam::release, 0.1f), assign(0, SoundParam::sustain, -0.3f),
                       assign(0, SoundParam::balance, 0.4f)};
    const AudioBuffer fixed = play(*zone, run);
    run.blocks = BlockSizes::random(1, 512, 7);
    CHECK(play(*zone, run) == fixed);
    run.blocks = BlockSizes::cycle({31, 33, 500, 1});
    CHECK(play(*zone, run) == fixed);
}

TEST_CASE("modulation sound: cutoff, reso and filter env are heard", "[modulation][sound][engine]")
{
    // A 3 kHz sine through an LP at 500 Hz.
    auto zone = pun::test::sampler_snapshot(pun::test::sine_sample(3000.0, rate, 1.0, 0.25), 69,
                                            pun::test::instant_envelope());
    zone->zone.filter.type = FilterType::low_pass;
    zone->zone.filter.cutoff_hz = 500.0;
    zone->zone.filter.envelope = pun::test::instant_envelope(); // the filter envelope sits at 1 (ADR 0174)
    const auto at = [&](const ProjectSnapshot& z, std::vector<ModAssignment> a, double hz) {
        Run run;
        run.macro = true;
        run.assignments = std::move(a);
        run.note_off = -1;
        return pun::test::dft_magnitude(window(play(z, run), 2400, 4800), rate, hz);
    };
    const double plain = at(*zone, {}, 3000.0);
    REQUIRE(plain > 0.0);
    CHECK(at(*zone, {assign(0, SoundParam::cutoff, 0.25f)}, 3000.0) > plain * 4.0);  // brighter
    CHECK(at(*zone, {assign(0, SoundParam::cutoff, -0.2f)}, 3000.0) < plain * 0.25); // darker
    // Env: +5 octaves at full level (the instant envelope sits at 1): 16 kHz.
    CHECK(at(*zone, {assign(0, SoundParam::filter_env, 0.25f)}, 3000.0) > plain * 4.0);
    // Reso: a sine at the cutoff gains with Q (0.707 at reso 0).
    auto at_cutoff = pun::test::sampler_snapshot(pun::test::sine_sample(1000.0, rate, 1.0, 0.25), 69,
                                                 pun::test::instant_envelope());
    at_cutoff->zone.filter.type = FilterType::low_pass;
    at_cutoff->zone.filter.cutoff_hz = 1000.0;
    const double flat = at(*at_cutoff, {}, 1000.0);
    CHECK(at(*at_cutoff, {assign(0, SoundParam::resonance, 0.6f)}, 1000.0) > flat * 4.0);
}

TEST_CASE("modulation sound: attack, decay, sustain and release times and levels", "[modulation][sound][engine]")
{
    // A DC sound (0.5), one note: MAIN is 0.5 x the envelope.
    const auto dc = [](pun::engine::AmpEnvelopeSettings amp) {
        return pun::test::sampler_snapshot(pun::test::dc_sample(0.5f, 96000), 69, amp);
    };
    const auto depth_for = [](SoundParam p, float from, float to) {
        return mod_to_unit(sound_param_spec(p), to) - mod_to_unit(sound_param_spec(p), from);
    };
    Run run;
    run.macro = true;
    run.frames = 14400;
    run.note = 69;
    SECTION("attack 0.05 s made 0.1 s: full level at 4800 frames")
    {
        pun::engine::AmpEnvelopeSettings amp = pun::test::instant_envelope();
        amp.attack_seconds = 0.05;
        run.note_off = -1;
        run.assignments = {assign(0, SoundParam::attack, depth_for(SoundParam::attack, 0.05f, 0.1f))};
        const AudioBuffer out = play(*dc(amp), run);
        CHECK(static_cast<double>(first_at(out, 0.5f)) == Approx(4799.0).margin(2.0));
        CHECK(out.channels[0][2399] == Approx(0.25f).margin(0.002f));
    }
    SECTION("decay 0.05 s made 0.1 s, sustain 0: the note ends at 4800 frames")
    {
        pun::engine::AmpEnvelopeSettings amp = pun::test::instant_envelope();
        amp.decay_seconds = 0.05;
        amp.sustain_level = 0.0f;
        run.note_off = -1;
        run.assignments = {assign(0, SoundParam::decay, depth_for(SoundParam::decay, 0.05f, 0.1f))};
        const AudioBuffer out = play(*dc(amp), run);
        CHECK(static_cast<double>(sounding_frames(out)) == Approx(4800.0).margin(2.0));
    }
    SECTION("sustain 0.5 pushed by 0.3: the note holds at 0.8")
    {
        pun::engine::AmpEnvelopeSettings amp = pun::test::instant_envelope();
        amp.sustain_level = 0.5f;
        run.note_off = -1;
        run.assignments = {assign(0, SoundParam::sustain, 0.3f)};
        const AudioBuffer out = play(*dc(amp), run);
        CHECK(out.channels[0][6000] == Approx(0.5f * 0.8f).epsilon(1e-5));
    }
    SECTION("release 0.05 s made 0.1 s: silent 4800 frames after the note off")
    {
        pun::engine::AmpEnvelopeSettings amp = pun::test::instant_envelope();
        amp.release_seconds = 0.05;
        run.note_off = 1000;
        run.assignments = {assign(0, SoundParam::release, depth_for(SoundParam::release, 0.05f, 0.1f))};
        const AudioBuffer out = play(*dc(amp), run);
        CHECK(static_cast<double>(sounding_frames(out)) == Approx(1000.0 + 4800.0).margin(2.0));
    }
}

TEST_CASE("modulation sound: A, D and R are read live; a stage in progress keeps its level and runs the rest "
          "at the new time",
          "[modulation][sound][engine]")
{
    Engine engine(manual_config());
    engine.set_master_limit_on(false);
    engine.prepare(rate, 512);
    pun::engine::AmpEnvelopeSettings amp = pun::test::instant_envelope();
    amp.attack_seconds = 0.1;  // 4800 frames
    amp.release_seconds = 0.2; // 9600 frames
    engine.publish(0, pun::test::sampler_snapshot(pun::test::dc_sample(1.0f, 96000), 69, amp));
    REQUIRE(engine.set_modulator(0, macro(0.0f)) == ModResult::ok);
    const auto& spec = sound_param_spec(SoundParam::attack);
    // Attack: at 1 the macro makes it 0.2 s; release: at 1, 0.1 s.
    REQUIRE(engine.assign_modulation(assign(0, SoundParam::attack, mod_to_unit(spec, 0.2f) - mod_to_unit(spec, 0.1f))) ==
            ModResult::ok);
    REQUIRE(engine.assign_modulation(assign(0, SoundParam::release, mod_to_unit(spec, 0.1f) - mod_to_unit(spec, 0.2f))) ==
            ModResult::ok);
    std::vector<float> out;
    const auto render = [&](std::int64_t frames, pun::test::Script script = {}) {
        OfflineRenderOptions o;
        o.script = std::move(script);
        const AudioBuffer b = pun::test::render_offline(engine, frames, o);
        out.insert(out.end(), b.channels[0].begin(), b.channels[0].end());
    };
    render(2432, {{0, Command::make_note_on(69, 1.0f)}}); // half way up (19 blocks of 128)
    CHECK(out.back() == Approx(2432.0f / 4800.0f).margin(1e-4f));
    REQUIRE(engine.set_modulator_setting(0, static_cast<std::size_t>(MacroSetting::value), 1.0f) == ModResult::ok);
    render(9600 - 2432);
    // The rest of the attack, (1 - 2432 / 4800) of 9600 frames: full at ~7168.
    std::size_t full = 0;
    while (full < out.size() && out[full] < 1.0f) {
        ++full;
    }
    CHECK(static_cast<double>(full) == Approx(2432.0 + (1.0 - 2432.0 / 4800.0) * 9600.0).margin(3.0));
    float step = 0.0f;
    for (std::size_t i = 1; i < full; ++i) {
        step = std::max(step, std::fabs(out[i] - out[i - 1]));
    }
    CHECK(step < 1.0f / 4800.0f + 1e-5f); // no jump where the time changed
    // Release: let go at 9600 with the macro back at 0 (0.2 s), then made
    // 0.1 s a quarter of the way down (2560 frames in).
    REQUIRE(engine.set_modulator_setting(0, static_cast<std::size_t>(MacroSetting::value), 0.0f) == ModResult::ok);
    render(2560, {{engine.sample_time(), Command::make_note_off(69)}});
    const std::size_t off = 9600;
    REQUIRE(engine.set_modulator_setting(0, static_cast<std::size_t>(MacroSetting::value), 1.0f) == ModResult::ok);
    render(9600);
    std::size_t end = out.size();
    while (end > 0 && out[end - 1] == 0.0f) {
        --end;
    }
    // The release keeps its phase p = 2560 / 9600 and runs (1 - p) of 4800.
    CHECK(static_cast<double>(end) == Approx(off + 2560.0 + (1.0 - 2560.0 / 9600.0) * 4800.0).margin(3.0));
    step = 0.0f;
    for (std::size_t i = off + 1; i < end; ++i) {
        step = std::max(step, std::fabs(out[i] - out[i - 1]));
    }
    CHECK(step < 0.002f); // the curve's steepest step at 0.1 s is ~5 / 4800
}

TEST_CASE("modulation sound: the balance moves from A to B; B offset pitches B", "[modulation][sound][engine]")
{
    auto zone = pun::test::sampler_snapshot(pun::test::sine_sample(440.0, rate, 1.0, 0.25), 69,
                                            pun::test::instant_envelope());
    zone->zone.b.sample = pun::test::sine_sample(660.0, rate, 1.0, 0.25);
    zone->zone.b.root_key = 69;
    zone->zone.balance = 0.0f; // A only
    Run run;
    run.macro = true;
    run.note_off = -1;
    run.frames = 24000;
    const auto mags = [&](const AudioBuffer& b, double hz) {
        return pun::test::dft_magnitude(window(b, 12000, 9600), rate, hz);
    };
    const AudioBuffer a_only = play(*zone, run);
    run.assignments = {assign(0, SoundParam::balance, 1.0f)};
    const AudioBuffer b_only = play(*zone, run);
    REQUIRE(mags(a_only, 440.0) > 0.05);
    CHECK(mags(a_only, 660.0) < mags(a_only, 440.0) * 1e-3);
    CHECK(mags(b_only, 440.0) < mags(b_only, 660.0) * 1e-3);
    CHECK(mags(b_only, 660.0) == Approx(mags(a_only, 440.0)).epsilon(0.01));
    // B offset -12 (a macro at 1 with depth -0.25 from 0), B alone: B an
    // octave down, played live (not cached).
    zone->zone.balance = 1.0f;
    run.assignments = {assign(0, SoundParam::b_offset, -0.25f)};
    run.note_at = 256; // B's offset is read at the note on, from the sub-block before
    const AudioBuffer down = play(*zone, run);
    const double f = pun::test::peak_frequency(window(down, 12000, 9600), rate, 300.0, 360.0);
    CHECK(std::abs(pun::test::cents_between(f, 330.0)) < 5.0);
    // A is not moved by B's offset (balance 0: A alone, the same render).
    zone->zone.balance = 0.0f;
    const AudioBuffer a_moved = play(*zone, run);
    run.assignments.clear();
    CHECK(a_moved == play(*zone, run));
}

TEST_CASE("modulation sound: removing the assignment gives the zone's own values back", "[modulation][sound][engine]")
{
    Engine engine(manual_config());
    engine.set_master_limit_on(false);
    engine.prepare(rate, 256);
    const auto zone = rich_zone();
    engine.publish(0, std::make_unique<ProjectSnapshot>(*zone));
    REQUIRE(engine.set_modulator(0, macro(1.0f)) == ModResult::ok);
    REQUIRE(engine.assign_modulation(assign(0, SoundParam::attack, 0.3f)) == ModResult::ok);
    REQUIRE(engine.assign_modulation(assign(0, SoundParam::cutoff, 0.3f)) == ModResult::ok);
    REQUIRE(engine.assign_modulation(assign(0, SoundParam::balance, 0.3f)) == ModResult::ok);
    REQUIRE(engine.push_command(Command::make_note_on(69, 1.0f))); // the zone's values move as its voices render
    (void)pun::test::render_offline(engine, 1024);
    CHECK(engine.voices().modulated(0));
    CHECK_FALSE(engine.voices().envelope(0) == AmpEnvelope::times(zone->zone.amp, rate));
    REQUIRE(engine.clear_modulator(0) == ModResult::ok);
    (void)pun::test::render_offline(engine, 1024);
    CHECK_FALSE(engine.voices().modulated(0));
    CHECK(engine.voices().envelope(0) == AmpEnvelope::times(zone->zone.amp, rate));
    CHECK(engine.voices().filter(0) == pun::engine::VoiceFilter::targets(zone->zone.filter, rate));
}

TEST_CASE("modulation sound: moving sound targets while notes play does not allocate or lock",
          "[modulation][sound][engine][realtime][rt-guard]")
{
    if constexpr (pun::engine::audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        EngineConfig config = manual_config();
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        engine.prepare(rate, 512);
        engine.publish(0, rich_zone());
        engine.publish(1, rich_zone());
        ModulatorSettings lfo = pun::engine::default_modulator_settings(ModType::lfo);
        REQUIRE(engine.set_modulator(1, lfo) == ModResult::ok);
        for (int round = 0; round < 36; ++round) {
            const auto p = static_cast<SoundParam>(round % pun::engine::sound_param_count);
            const auto m = static_cast<std::uint8_t>(round % 2);
            switch (round % 4) {
            case 0: REQUIRE(engine.set_modulator(0, macro(0.1f * static_cast<float>(round % 10))) == ModResult::ok); break;
            case 1: REQUIRE(engine.assign_modulation(assign(m, p, 0.4f, static_cast<std::size_t>(round % 2))) == ModResult::ok); break;
            case 2: (void)engine.remove_modulation(m, sound_address(0, p), false); break;
            default: REQUIRE(engine.assign_modulation(assign(1, p, -0.3f)) == ModResult::ok); break;
            }
            REQUIRE(engine.push_command(round % 3 == 2 ? Command::make_note_off(69) : Command::make_note_on(69, 1.0f)));
            for (int b = 0; b < 3; ++b) {
                std::vector<float> l(512, 0.0f);
                std::vector<float> r(512, 0.0f);
                float* outputs[] = {l.data(), r.data()};
                engine.render(nullptr, 0, outputs, 2, round % 3 == 0 ? 512u : 77u);
                Event e{};
                while (engine.pop_event(e)) {
                }
            }
        }
        CHECK(log.total() == 0);
    }
}
