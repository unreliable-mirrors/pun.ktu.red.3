// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Modulation: the TRACK FX and MIDI FX targets (issue #115, ADR 0135, 0136,
// 0143). Each slot's parameters by index, and a TRACK FX slot's Mix; what
// an index means is the type's in the slot. TRACK FX run sub-block by
// sub-block with the sums; MIDI FX read the last sub-block evaluated at
// their event points.
//
// The renders are offline, MAIN without the limiter (bit-exact), a MACRO as
// the source: a constant macro must render as the parameter set to the
// value it gives.

#include "support/offline_render.hpp"
#include "support/realtime_stress.hpp"
#include "support/signal_analysis.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/clip.hpp>
#include <pun/engine/clip_store.hpp>
#include <pun/engine/effect.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/midi_fx.hpp>
#include <pun/engine/mod_matrix.hpp>
#include <pun/engine/mod_params.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <span>
#include <vector>

using Catch::Approx;
using pun::engine::ArpMidiEffect;
using pun::engine::Command;
using pun::engine::effect_mod_spec;
using pun::engine::EffectType;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::Event;
using pun::engine::FilterEffect;
using pun::engine::MacroSetting;
using pun::engine::midi_fx_address;
using pun::engine::midi_fx_mod_spec;
using pun::engine::MidiFxType;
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
using pun::engine::OffsetMidiEffect;
using pun::engine::PassThroughEffect;
using pun::engine::track_fx_address;
using pun::engine::track_fx_mix_param;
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

// A short-edged envelope, so a note's length shows in the output.
pun::engine::AmpEnvelopeSettings short_envelope()
{
    pun::engine::AmpEnvelopeSettings amp;
    amp.attack_seconds = 0.001;
    amp.decay_seconds = 0.0;
    amp.sustain_level = 1.0f;
    amp.release_seconds = 0.002;
    return amp;
}

struct Run {
    std::function<void(Engine&)> setup;  // the chains, before the macro and the assignments
    std::vector<ModAssignment> assignments;
    float macro_value = 1.0f;
    bool macro = false;
    std::int64_t frames = 9600;
    std::int64_t note_at = 0;
    std::int64_t note_off = -1; // < 0: held
    std::uint8_t note = 69;
    BlockSizes blocks = BlockSizes::fixed(128);
};

AudioBuffer play(const Run& run)
{
    Engine engine(manual_config());
    engine.set_master_limit_on(false); // bit-exact MAIN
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
    o.script.push_back({run.note_at, Command::make_note_on(run.note, 1.0f, 0, 0)});
    if (run.note_off >= 0) {
        o.script.push_back({run.note_off, Command::make_note_off(run.note, 0, 0)});
    }
    return pun::test::render_offline(engine, run.frames, o);
}

// The largest difference between two renders over [from, to) (both channels).
float max_diff(const AudioBuffer& a, const AudioBuffer& b, std::size_t from = 0, std::size_t to = 0)
{
    float d = 0.0f;
    for (std::size_t c = 0; c < 2; ++c) {
        const std::size_t end = to == 0 ? std::min(a.channels[c].size(), b.channels[c].size()) : to;
        for (std::size_t i = from; i < end; ++i) {
            d = std::max(d, std::abs(a.channels[c][i] - b.channels[c][i]));
        }
    }
    return d;
}

float rms_of(const AudioBuffer& b, std::size_t from, std::size_t to)
{
    double sum = 0.0;
    for (std::size_t i = from; i < to; ++i) {
        sum += static_cast<double>(b.channels[0][i]) * b.channels[0][i];
    }
    return static_cast<float>(std::sqrt(sum / static_cast<double>(to - from)));
}

std::size_t sounding(const AudioBuffer& b)
{
    return static_cast<std::size_t>(
        std::count_if(b.channels[0].begin(), b.channels[0].end(), [](float x) { return x != 0.0f; }));
}

constexpr std::size_t gain = PassThroughEffect::gain;
constexpr std::size_t offset = PassThroughEffect::offset;

} // namespace

TEST_CASE("modulation fx: the registry addresses TRACK FX and MIDI FX by slot and index; the type gives the spec",
          "[modulation][fx]")
{
    const ModParamIndex index(16);
    std::vector<bool> seen(index.size(), false);
    STATIC_REQUIRE(pun::engine::track_fx_mod_slots == 8); // ADR 0245: TRACK FX slots 0-7
    STATIC_REQUIRE(pun::engine::midi_fx_mod_slots == 4);
    for (std::size_t t = 0; t < 16; ++t) {
        for (std::size_t s = 0; s < 8; ++s) {
            for (std::size_t p = 0; p < 9; ++p) {
                const std::size_t i = index.index(track_fx_address(t, s, p));
                REQUIRE(i < index.size());
                CHECK(i == index.track_fx(t, s, p));
                CHECK_FALSE(seen[i]);
                seen[i] = true;
                if (s < 4) {
                    const std::size_t j = index.index(midi_fx_address(t, s, p));
                    REQUIRE(j < index.size());
                    CHECK(j == index.midi_fx(t, s, p));
                    CHECK_FALSE(seen[j]);
                    seen[j] = true;
                }
            }
        }
    }
    CHECK(index.valid(track_fx_address(0, 4, 0)));
    CHECK(index.valid(track_fx_address(15, 7, 8)));
    CHECK_FALSE(index.valid(track_fx_address(0, 8, 0)));
    CHECK_FALSE(index.valid(track_fx_address(0, 0, 9)));
    CHECK_FALSE(index.valid(midi_fx_address(0, 4, 0)));
    CHECK_FALSE(index.valid(midi_fx_address(0, 0, 9)));
    CHECK_FALSE(index.valid(track_fx_address(16, 0, 0)));

    // The specs: the tiles' ranges and curves; choices and switches are not targets.
    const ModParamSpec* cutoff = effect_mod_spec(EffectType::filter, FilterEffect::cutoff);
    REQUIRE(cutoff != nullptr);
    CHECK(cutoff->curve == ModCurve::log);
    CHECK(mod_from_unit(*cutoff, 0.5f) == Approx(std::sqrt(20.0 * 20000.0)).epsilon(1e-5));
    CHECK(effect_mod_spec(EffectType::filter, FilterEffect::mode) == nullptr);
    CHECK(effect_mod_spec(EffectType::filter, FilterEffect::slope) == nullptr);
    CHECK(effect_mod_spec(EffectType::tremolo, pun::engine::TremoloEffect::division) == nullptr);
    CHECK(effect_mod_spec(EffectType::tremolo, pun::engine::TremoloEffect::free_hz)->curve == ModCurve::log);
    CHECK(effect_mod_spec(EffectType::tremolo, pun::engine::TremoloEffect::depth) != nullptr);
    CHECK(effect_mod_spec(EffectType::distortion, pun::engine::DistortionEffect::type) == nullptr);
    CHECK(effect_mod_spec(EffectType::distortion, pun::engine::DistortionEffect::drive)->max == 48.0f);
    CHECK(effect_mod_spec(EffectType::bitcrusher, pun::engine::BitcrusherEffect::downsample)->curve == ModCurve::log);
    CHECK(effect_mod_spec(EffectType::bitcrusher, pun::engine::BitcrusherEffect::dither) == nullptr);
    CHECK(effect_mod_spec(EffectType::none, 0) == nullptr);
    const ModParamSpec* gate = midi_fx_mod_spec(MidiFxType::arp, ArpMidiEffect::gate);
    REQUIRE(gate != nullptr);
    CHECK(gate->min == ArpMidiEffect::min_gate);
    CHECK(midi_fx_mod_spec(MidiFxType::arp, ArpMidiEffect::swing)->max == ArpMidiEffect::max_swing);
    CHECK(midi_fx_mod_spec(MidiFxType::arp, ArpMidiEffect::division)->min == -2.0f); // issue #437: 1 BAR .. 1/32
    CHECK(midi_fx_mod_spec(MidiFxType::arp, ArpMidiEffect::octaves) == nullptr);
    CHECK(midi_fx_mod_spec(MidiFxType::chord, pun::engine::ChorderMidiEffect::strum)->max == 250.0f);
    CHECK(midi_fx_mod_spec(MidiFxType::chord, pun::engine::ChorderMidiEffect::vel_tilt)->min == -1.0f);
    CHECK(midi_fx_mod_spec(MidiFxType::chord, pun::engine::ChorderMidiEffect::custom) == nullptr);
    CHECK(midi_fx_mod_spec(MidiFxType::offset, OffsetMidiEffect::offset)->max == 24.0f);
    CHECK(midi_fx_mod_spec(MidiFxType::offset, OffsetMidiEffect::mode) == nullptr);

    // Assigning to an empty slot is fine (the address is by slot).
    Engine engine(manual_config());
    CHECK(engine.assign_modulation(assign(0, track_fx_address(0, 3, 2), 0.5f)) == ModResult::ok);
    CHECK(engine.assign_modulation(assign(0, midi_fx_address(15, 3, 8), 0.5f)) == ModResult::ok);
    CHECK(engine.assign_modulation(assign(0, track_fx_address(0, 7, 2), 0.5f)) == ModResult::ok); // slot 8
    CHECK(engine.assign_modulation(assign(0, track_fx_address(0, 8, 0), 0.5f)) == ModResult::invalid);
    CHECK(engine.assign_modulation(assign(0, midi_fx_address(0, 4, 0), 0.5f)) == ModResult::invalid);
}

TEST_CASE("modulation fx: slots 5-8 are modulated by slot as the first four", "[modulation][fx][engine]")
{
    // ADR 0245 (issue #216): slot 8's offset and slot 5's Mix, with slots
    // 1-4 empty and 6-7 holding effects of their own.
    const auto& spec = *effect_mod_spec(EffectType::pass_through, offset);
    const float depth = 0.15f;
    const float value = moved(spec, 0.0f, depth);
    const auto chains = [](float slot8_offset, float slot5_mix) {
        return [=](Engine& e) {
            REQUIRE(e.set_track_fx(0, 4, EffectType::pass_through));
            REQUIRE(e.set_track_fx_param(0, 4, gain, 0.0f));
            REQUIRE(e.set_track_fx_mix(0, 4, slot5_mix));
            REQUIRE(e.set_track_fx(0, 5, EffectType::pass_through));
            REQUIRE(e.set_track_fx_param(0, 5, gain, 0.5f));
            REQUIRE(e.set_track_fx(0, 7, EffectType::pass_through));
            REQUIRE(e.set_track_fx_param(0, 7, offset, slot8_offset));
        };
    };
    for (const BlockSizes& blocks : {BlockSizes::fixed(128), BlockSizes::random(1, 512, 7)}) {
        Run reference;
        reference.blocks = blocks;
        reference.setup = chains(value, 0.75f);
        Run modulated;
        modulated.blocks = blocks;
        modulated.setup = chains(0.0f, 0.5f);
        modulated.macro = true;
        modulated.assignments = {assign(0, track_fx_address(0, 7, offset), depth),
                                 assign(0, track_fx_address(0, 4, track_fx_mix_param), 0.25f)};
        const AudioBuffer a = play(reference);
        const AudioBuffer b = play(modulated);
        // The Mix moves through its fade from 0.5 at the start (as the Mix knob
        // would from its old value); after it, the same.
        CHECK(max_diff(a, b, 2048) == 0.0f);
        Run plain;
        plain.blocks = blocks;
        plain.setup = chains(0.0f, 0.5f);
        CHECK(max_diff(play(plain), b, 2048) > 0.2f);
    }
}

TEST_CASE("modulation fx: a macro moves a TRACK FX parameter as the parameter set to its value, by slot",
          "[modulation][fx][engine]")
{
    const auto& spec = *effect_mod_spec(EffectType::pass_through, offset);
    const float depth = 0.15f;
    const float value = moved(spec, 0.0f, depth);
    REQUIRE(value == Approx(0.3f));
    for (const BlockSizes& blocks : {BlockSizes::fixed(128), BlockSizes::random(1, 512, 7)}) {
        // Two test effects: slot 1's offset modulated, slot 0's gain at 0.5.
        const auto chains = [](float slot1_offset) {
            return [slot1_offset](Engine& e) {
                REQUIRE(e.set_track_fx(0, 0, EffectType::pass_through));
                REQUIRE(e.set_track_fx(0, 1, EffectType::pass_through));
                REQUIRE(e.set_track_fx_param(0, 0, gain, 0.5f));
                REQUIRE(e.set_track_fx_param(0, 1, offset, slot1_offset));
            };
        };
        Run reference;
        reference.blocks = blocks;
        reference.setup = chains(value);
        Run modulated;
        modulated.blocks = blocks;
        modulated.setup = chains(0.0f);
        modulated.macro = true;
        modulated.assignments = {assign(0, track_fx_address(0, 1, offset), depth)};
        const AudioBuffer a = play(reference);
        const AudioBuffer b = play(modulated);
        CHECK(max_diff(a, b) == 0.0f);
        // Heard: the DC the offset adds.
        Run plain;
        plain.blocks = blocks;
        plain.setup = chains(0.0f);
        CHECK(max_diff(play(plain), b) > 0.2f);
        // Slot 0 addressed instead: its offset, before the gain of... its own (0.5 x in + 0.3).
        Run slot0 = modulated;
        slot0.assignments = {assign(0, track_fx_address(0, 0, offset), depth)};
        Run slot0_reference = reference;
        slot0_reference.setup = [value](Engine& e) {
            REQUIRE(e.set_track_fx(0, 0, EffectType::pass_through));
            REQUIRE(e.set_track_fx(0, 1, EffectType::pass_through));
            REQUIRE(e.set_track_fx_param(0, 0, gain, 0.5f));
            REQUIRE(e.set_track_fx_param(0, 0, offset, value));
        };
        CHECK(max_diff(play(slot0_reference), play(slot0)) == 0.0f);
    }
}

TEST_CASE("modulation fx: a macro pulls a TRACK FILTER's cutoff down, heard", "[modulation][fx][engine]")
{
    const auto filter = [](Engine& e) {
        REQUIRE(e.set_track_fx(0, 0, EffectType::filter));
        REQUIRE(e.set_track_fx_param(0, 0, FilterEffect::cutoff, 20000.0f));
    };
    Run open;
    open.setup = filter;
    Run closed = open;
    closed.macro = true;
    closed.assignments = {assign(0, track_fx_address(0, 0, FilterEffect::cutoff), -0.8f)}; // to about 80 Hz
    const AudioBuffer a = play(open);
    const AudioBuffer b = play(closed);
    const float before = rms_of(a, 2400, 9600);
    const float after = rms_of(b, 2400, 9600);
    CHECK(before > 0.1f);
    CHECK(after < before * 0.25f); // 440 Hz, over two octaves above an 80 Hz low-pass
    // As the filter set there (within the glide's float noise).
    Run set = open;
    set.setup = [](Engine& e) {
        REQUIRE(e.set_track_fx(0, 0, EffectType::filter));
        REQUIRE(e.set_track_fx_param(0, 0, FilterEffect::cutoff,
                                     moved(*effect_mod_spec(EffectType::filter, FilterEffect::cutoff), 20000.0f, -0.8f)));
    };
    CHECK(max_diff(play(set), b, 2400, 9600) < 1e-4f);
}

TEST_CASE("modulation fx: a macro moves a slot's Mix through its fade, as the Mix knob", "[modulation][fx][engine]")
{
    // A test effect adding DC 0.5, at Mix 0. After 100 ms the macro jumps
    // to `to`, or the Mix knob is set to it: the same 20 ms fade.
    const auto render_with = [](bool modulate, float to) {
        Engine engine(manual_config());
        engine.set_master_limit_on(false);
        engine.prepare(rate, 512);
        pun::test::publish_a440(engine, short_envelope());
        REQUIRE(engine.set_track_fx(0, 0, EffectType::pass_through));
        REQUIRE(engine.set_track_fx_param(0, 0, offset, 0.5f));
        REQUIRE(engine.set_track_fx_mix(0, 0, 0.0f));
        REQUIRE(engine.set_modulator(0, macro(0.0f)) == ModResult::ok);
        if (modulate) {
            REQUIRE(engine.assign_modulation(assign(0, track_fx_address(0, 0, track_fx_mix_param), 1.0f)) ==
                    ModResult::ok);
        }
        OfflineRenderOptions o;
        o.script.push_back({0, Command::make_note_on(69, 1.0f, 0, 0)});
        AudioBuffer out = pun::test::render_offline(engine, 4800, o);
        if (modulate) {
            REQUIRE(engine.set_modulator(0, macro(to)) == ModResult::ok);
        } else {
            REQUIRE(engine.set_track_fx_mix(0, 0, to));
        }
        const AudioBuffer rest = pun::test::render_offline(engine, 9600, {});
        for (std::size_t c = 0; c < 2; ++c) {
            out.channels[c].insert(out.channels[c].end(), rest.channels[c].begin(), rest.channels[c].end());
        }
        return out;
    };
    const AudioBuffer knob = render_with(false, 1.0f);
    const AudioBuffer m = render_with(true, 1.0f);
    CHECK(max_diff(knob, m) == 0.0f);
    // Heard: the DC comes in over the fade.
    const AudioBuffer still = render_with(false, 0.0f);
    CHECK(max_diff(still, m, 0, 4800) == 0.0f);
    CHECK(max_diff(still, m, 4800, 4800 + 128) < 0.1f);
    CHECK(max_diff(still, m, 4800 + 2400, 14400) > 0.45f);
    // A macro at 0.5: the Mix at 0.5.
    CHECK(max_diff(render_with(false, 0.5f), render_with(true, 0.5f)) < 1e-6f);
}

TEST_CASE("modulation fx: an address keeps its slot and index through a type change; a choice index is ignored",
          "[modulation][fx][engine]")
{
    // Slot 0's parameter 1 modulated: a TREMOLO's synced division (a
    // choice: ignored), then, replaced, the test effect's offset or a
    // DISTORTION's tone.
    const float depth = 0.15f;
    const auto render_with = [&](EffectType type, bool modulate, std::function<void(Engine&)> params,
                                 AudioBuffer* first = nullptr) {
        Engine engine(manual_config());
        engine.set_master_limit_on(false);
        engine.prepare(rate, 512);
        pun::test::publish_a440(engine, short_envelope());
        REQUIRE(engine.set_track_fx(0, 0, EffectType::tremolo));
        REQUIRE(engine.set_modulator(0, macro(1.0f)) == ModResult::ok);
        if (modulate) {
            REQUIRE(engine.assign_modulation(assign(0, track_fx_address(0, 0, 1), depth)) == ModResult::ok);
        }
        OfflineRenderOptions o;
        o.script.push_back({0, Command::make_note_on(69, 1.0f, 0, 0)});
        AudioBuffer a = pun::test::render_offline(engine, 4800, o);
        if (first != nullptr) {
            *first = a;
        }
        REQUIRE(engine.set_track_fx(0, 0, type)); // replaced: a 20 ms crossfade
        if (params) {
            params(engine);
        }
        return pun::test::render_offline(engine, 9600, {});
    };
    // TREMOLO: parameter 1 is the synced division, a choice: as unmodulated.
    AudioBuffer trem;
    AudioBuffer trem_plain;
    (void)render_with(EffectType::pass_through, true, {}, &trem);
    (void)render_with(EffectType::pass_through, false, {}, &trem_plain);
    CHECK(max_diff(trem, trem_plain) < 1e-5f);
    // The test effect: parameter 1 is its offset.
    const float value = moved(*effect_mod_spec(EffectType::pass_through, offset), 0.0f, depth);
    const AudioBuffer pass = render_with(EffectType::pass_through, true, {});
    const AudioBuffer pass_set = render_with(EffectType::pass_through, false,
                                             [&](Engine& e) { REQUIRE(e.set_track_fx_param(0, 0, offset, value)); });
    const AudioBuffer pass_plain = render_with(EffectType::pass_through, false, {});
    CHECK(max_diff(pass, pass_set, 1200, 9600) < 1e-6f);
    CHECK(max_diff(pass, pass_plain, 1200, 9600) > 0.25f);
    // DISTORTION: parameter 1 is its tone.
    const float tone = moved(*effect_mod_spec(EffectType::distortion, 1), 0.8f, depth);
    const AudioBuffer dist = render_with(EffectType::distortion, true, {});
    const AudioBuffer dist_set = render_with(EffectType::distortion, false,
                                             [&](Engine& e) { REQUIRE(e.set_track_fx_param(0, 0, 1, tone)); });
    const AudioBuffer dist_plain = render_with(EffectType::distortion, false, {});
    CHECK(max_diff(dist, dist_set, 1200, 9600) < 1e-4f);
    CHECK(max_diff(dist, dist_plain, 1200, 9600) > 1e-3f);
}

TEST_CASE("modulation fx: a macro moves an ARP's gate at its steps", "[modulation][fx][midi-fx][engine]")
{
    const auto& spec = *midi_fx_mod_spec(MidiFxType::arp, ArpMidiEffect::gate);
    const float depth = 0.5f;
    const float value = moved(spec, 0.1f, depth);
    const auto arp = [](float gate_value) {
        return [gate_value](Engine& e) {
            REQUIRE(e.set_track_midi_fx(0, 0, MidiFxType::arp));
            REQUIRE(e.set_track_midi_fx_param(0, 0, ArpMidiEffect::gate, gate_value));
        };
    };
    for (const BlockSizes& blocks : {BlockSizes::fixed(128), BlockSizes::random(1, 512, 3)}) {
        Run base;
        base.blocks = blocks;
        base.frames = 48000; // 1/16 steps every 6000 frames at 120 BPM
        base.note_at = 1000;
        base.setup = arp(0.1f);
        Run modulated = base;
        modulated.macro = true;
        modulated.assignments = {assign(0, midi_fx_address(0, 0, ArpMidiEffect::gate), depth)};
        Run set = base;
        set.setup = arp(value);
        const AudioBuffer a = play(base);
        const AudioBuffer b = play(modulated);
        CHECK(max_diff(play(set), b) == 0.0f);
        // Heard: the notes last about 6 times longer.
        CHECK(sounding(b) > 4 * sounding(a));
    }
}

TEST_CASE("modulation fx: a macro moves an OFFSET, read at each note", "[modulation][fx][midi-fx][engine]")
{
    const auto offset_fx = [](float semitones) {
        return [semitones](Engine& e) {
            REQUIRE(e.set_track_midi_fx(0, 0, MidiFxType::offset));
            REQUIRE(e.set_track_midi_fx_param(0, 0, OffsetMidiEffect::offset, semitones));
        };
    };
    Run modulated;
    modulated.note_at = 1000; // after the first block: the chain has the sums
    modulated.setup = offset_fx(0.0f);
    modulated.macro = true;
    modulated.assignments = {assign(0, midi_fx_address(0, 0, OffsetMidiEffect::offset), 0.25f)}; // +12
    Run set = modulated;
    set.macro = false;
    set.assignments.clear();
    set.setup = offset_fx(12.0f);
    Run plain = set;
    plain.setup = offset_fx(0.0f);
    const AudioBuffer m = play(modulated);
    CHECK(max_diff(play(set), m) == 0.0f);
    CHECK(max_diff(play(plain), m) > 0.1f);
    const double hz = pun::test::estimate_frequency(std::span<const float>(m.channels[0]).subspan(2000, 4800), rate);
    CHECK(hz == Approx(880.0).epsilon(0.01));
}

namespace {

// Issue #291: OFFSET modulated, notes on a block's first frame (every live
// note: a live command has no offset) and inside blocks.

// An LFO, FREE at `hz`, SINE.
ModulatorSettings free_lfo(float hz)
{
    ModulatorSettings s = pun::engine::default_modulator_settings(ModType::lfo);
    s.values[static_cast<std::size_t>(pun::engine::LfoSetting::rate_mode)] =
        static_cast<float>(pun::engine::LfoRateMode::free);
    s.values[static_cast<std::size_t>(pun::engine::LfoSetting::free_hz)] = hz;
    return s;
}

EngineConfig cached_config()
{
    EngineConfig config = manual_config();
    config.pitch_cache.range_semitones = 24;
    return config;
}

// A track 0 playing the A440 sample with OFFSET in `slot` (the slots before
// it hold a GLIDE and a PASS THROUGH, which leave short notes as they are),
// every key +-24 cached (each note in tune from its first frame), 2400
// frames rendered (10 blocks of 240, 12 of 200).
Engine& offset_engine(Engine& engine, std::size_t slot)
{
    engine.set_master_limit_on(false);
    engine.prepare(rate, 512);
    pun::test::publish_a440(engine, short_envelope());
    OfflineRenderOptions o;
    o.blocks = BlockSizes::fixed(240);
    (void)pun::test::render_offline(engine, 1200, o);
    REQUIRE(pun::test::fill_pitch_cache(engine) > 0);
    (void)pun::test::render_offline(engine, 1200, o);
    REQUIRE(engine.sample_time() == 2400);
    if (slot > 0) {
        REQUIRE(engine.set_track_midi_fx(0, 0, MidiFxType::glide));
    }
    if (slot > 1) {
        REQUIRE(engine.set_track_midi_fx(0, 1, MidiFxType::pass_through));
    }
    REQUIRE(engine.set_track_midi_fx(0, slot, MidiFxType::offset));
    return engine;
}

// The semitones above A440 the note in [at, at + len) sounded at.
int semitones_at(const AudioBuffer& b, std::int64_t at, std::int64_t len)
{
    const double hz = pun::test::estimate_frequency(
        std::span<const float>(b.channels[0]).subspan(static_cast<std::size_t>(at + 300), static_cast<std::size_t>(len - 600)),
        rate);
    REQUIRE(hz > 0.0);
    return static_cast<int>(std::lround(12.0 * std::log2(hz / 440.0)));
}

std::size_t distinct(std::vector<int> v)
{
    std::sort(v.begin(), v.end());
    return static_cast<std::size_t>(std::unique(v.begin(), v.end()) - v.begin());
}

// Live notes of `len` frames at `at` (frames from the render's start, with
// `blocks`), and the semitones each one sounded at.
std::vector<int> live_notes(std::size_t slot, const std::vector<std::int64_t>& at, std::int64_t len, BlockSizes blocks,
                            const ModulatorSettings& source, ModAssignment a)
{
    Engine engine(cached_config());
    offset_engine(engine, slot);
    REQUIRE(engine.set_modulator(0, source) == ModResult::ok);
    a.target = midi_fx_address(0, slot, OffsetMidiEffect::offset);
    REQUIRE(engine.assign_modulation(a) == ModResult::ok);
    OfflineRenderOptions o;
    o.blocks = blocks;
    const std::int64_t start = engine.sample_time();
    for (const std::int64_t t : at) {
        o.script.push_back({start + t, Command::make_note_on(69, 1.0f, 0, 0)});
        o.script.push_back({start + t + len, Command::make_note_off(69, 0, 0)});
    }
    const AudioBuffer b = pun::test::render_offline(engine, at.back() + len + 2400, o);
    std::vector<int> out;
    for (const std::int64_t t : at) {
        out.push_back(semitones_at(b, t, len));
    }
    return out;
}

} // namespace

TEST_CASE("modulation fx: an LFO on OFFSET moves live notes on a block's first frame, in any slot (issue #291)",
          "[modulation][fx][midi-fx][engine]")
{
    const std::size_t slot = GENERATE(std::size_t{0}, std::size_t{2});
    INFO("OFFSET in slot " << slot);
    // A note every 12000 frames: with 240-frame blocks each on a block's
    // first frame; one frame later, each inside a block.
    std::vector<std::int64_t> on_block;
    std::vector<std::int64_t> inside;
    for (std::int64_t k = 0; k < 10; ++k) {
        on_block.push_back(2400 + k * 12000);
        inside.push_back(2400 + k * 12000 + 1);
    }
    const ModAssignment a = assign(0, {}, 0.25f); // +-12 semitones
    ModAssignment bi = a;
    bi.from = -0.25f;
    const std::vector<int> first = live_notes(slot, on_block, 4800, BlockSizes::fixed(240), free_lfo(0.4f), bi);
    const std::vector<int> later = live_notes(slot, inside, 4800, BlockSizes::fixed(240), free_lfo(0.4f), bi);
    for (std::size_t k = 0; k < first.size(); ++k) {
        INFO("note " << k << ": " << first[k] << " / " << later[k]);
        CHECK(std::abs(first[k] - later[k]) <= 1); // 1 frame apart: the same note (or a rounding step)
    }
    CHECK(distinct(first) >= 5); // the LFO's notes, not the base's every time
    CHECK(*std::max_element(first.begin(), first.end()) >= 10);
    CHECK(*std::min_element(first.begin(), first.end()) <= -10);
}

TEST_CASE("modulation fx: a STEP on OFFSET plays each step's note for live notes on a block's first frame (issue #291)",
          "[modulation][fx][midi-fx][engine]")
{
    const std::size_t slot = GENERATE(std::size_t{0}, std::size_t{2});
    INFO("OFFSET in slot " << slot);
    // 16 steps of 1/8 (12000 frames at 120 BPM), step k at k / 15.
    ModulatorSettings step = pun::engine::default_modulator_settings(ModType::step);
    step.values[static_cast<std::size_t>(pun::engine::StepSetting::length)] = 1.0f;
    for (std::size_t k = 0; k < 16; ++k) {
        step.values[pun::engine::step_value_setting(k)] = static_cast<float>(k) / 15.0f;
    }
    ModAssignment a = assign(0, {}, 0.5f); // 0..+24 semitones
    // A note a quarter into each of the first 10 steps, on a block's first
    // frame (200-frame blocks).
    std::vector<std::int64_t> at;
    for (std::int64_t k = 0; k < 10; ++k) {
        at.push_back(3000 + k * 12000);
    }
    const std::vector<int> notes = live_notes(slot, at, 6000, BlockSizes::fixed(200), step, a);
    for (std::size_t k = 0; k < notes.size(); ++k) {
        INFO("step " << k);
        CHECK(notes[k] == static_cast<int>(std::lround(24.0 * static_cast<double>(k) / 15.0)));
    }
}

TEST_CASE("modulation fx: an LFO on OFFSET moves a clip's notes on a block's first frame (issue #291)",
          "[modulation][fx][midi-fx][engine][clips]")
{
    const std::size_t slot = GENERATE(std::size_t{0}, std::size_t{2});
    INFO("OFFSET in slot " << slot);
    // A note on each beat of 2 bars (24000 frames at 120 BPM), 1/16 long.
    const auto play = [slot](BlockSizes blocks) {
        Engine engine(cached_config());
        offset_engine(engine, slot);
        REQUIRE(engine.set_modulator(0, free_lfo(0.3f)) == ModResult::ok);
        ModAssignment a = assign(0, midi_fx_address(0, slot, OffsetMidiEffect::offset), 0.25f);
        a.from = -0.25f;
        REQUIRE(engine.assign_modulation(a) == ModResult::ok);
        pun::engine::ClipContents c;
        c.beats = 8;
        for (pun::engine::ClipTick k = 0; k < 8; ++k) {
            c.notes.push_back(pun::engine::ClipNote{69, k * pun::engine::ticks_per_beat, 240, 127, false});
        }
        const pun::engine::ClipId id = engine.clip_store().create(pun::engine::normalize(std::move(c)));
        REQUIRE(engine.push_command(Command::make_transport(pun::engine::TransportAction::start)));
        REQUIRE(engine.play_clip(0, id));
        OfflineRenderOptions o;
        o.blocks = blocks;
        return pun::test::render_offline(engine, 96000 + 8 * 24000 + 4800, o); // the launch may wait for a bar line
    };
    const AudioBuffer on_block = play(BlockSizes::fixed(240)); // each beat on a block's first frame
    const AudioBuffer any = play(BlockSizes::random(1, 512, 291));
    // Where the first note starts (the launch's bar line).
    std::int64_t first = 0;
    while (first < static_cast<std::int64_t>(on_block.channels[0].size()) && on_block.channels[0][first] == 0.0f) {
        ++first;
    }
    REQUIRE(first <= 96000);
    std::vector<int> notes;
    for (std::int64_t k = 0; k < 8; ++k) {
        const std::int64_t at = first + k * 24000;
        const int a = semitones_at(on_block, at, 5000);
        const int b = semitones_at(any, at, 5000);
        INFO("beat " << k << ": " << a << " / " << b);
        CHECK(std::abs(a - b) <= 1);
        notes.push_back(a);
    }
    CHECK(distinct(notes) >= 5);
}

TEST_CASE("modulation fx: bit-identical without assignments, with assignments that add 0, and on other tracks",
          "[modulation][fx][engine]")
{
    const auto chains = [](Engine& e) {
        REQUIRE(e.set_track_fx(0, 0, EffectType::filter));
        REQUIRE(e.set_track_fx_param(0, 0, FilterEffect::cutoff, 900.0f));
        REQUIRE(e.set_track_fx(0, 1, EffectType::tremolo));
        REQUIRE(e.set_track_fx(0, 2, EffectType::distortion));
        REQUIRE(e.set_track_fx_mix(0, 2, 0.5f));
        REQUIRE(e.set_track_midi_fx(0, 0, MidiFxType::arp));
        REQUIRE(e.set_track_midi_fx_param(0, 0, ArpMidiEffect::gate, 0.3f));
        REQUIRE(e.set_track_midi_fx(0, 1, MidiFxType::chord));
        REQUIRE(e.set_track_midi_fx_param(0, 1, pun::engine::ChorderMidiEffect::strum, 20.0f));
    };
    for (const BlockSizes& blocks : {BlockSizes::fixed(128), BlockSizes::random(1, 512, 11)}) {
        Run plain;
        plain.blocks = blocks;
        plain.frames = 30000;
        plain.note_at = 500;
        plain.setup = chains;
        Run zero = plain;
        zero.macro = true;
        zero.macro_value = 0.0f;
        for (std::size_t s = 0; s < 4; ++s) {
            for (std::size_t p = 0; p < 9; ++p) {
                zero.assignments.push_back(assign(0, track_fx_address(0, s, p), 0.7f));
                zero.assignments.push_back(assign(0, midi_fx_address(0, s, p), -0.7f));
            }
        }
        Run other = plain;
        other.macro = true;
        for (std::size_t p = 0; p < 9; ++p) {
            other.assignments.push_back(assign(0, track_fx_address(1, 0, p), 0.7f));
            other.assignments.push_back(assign(0, midi_fx_address(1, 0, p), 0.7f));
        }
        const AudioBuffer a = play(plain);
        CHECK(rms_of(a, 0, 30000) > 0.01f);
        CHECK(max_diff(a, play(zero)) == 0.0f);
        CHECK(max_diff(a, play(other)) == 0.0f);
    }
}

TEST_CASE("modulation fx: removing the modulation restores the base", "[modulation][fx][engine]")
{
    Engine engine(manual_config());
    engine.set_master_limit_on(false);
    engine.prepare(rate, 512);
    pun::test::publish_a440(engine, short_envelope());
    REQUIRE(engine.set_track_fx(0, 0, EffectType::pass_through));
    REQUIRE(engine.set_track_midi_fx(0, 0, MidiFxType::offset));
    REQUIRE(engine.set_modulator(0, macro(1.0f)) == ModResult::ok);
    REQUIRE(engine.assign_modulation(assign(0, track_fx_address(0, 0, offset), 0.25f)) == ModResult::ok);
    REQUIRE(engine.assign_modulation(assign(0, midi_fx_address(0, 0, OffsetMidiEffect::offset), 0.25f)) == ModResult::ok);
    (void)pun::test::render_offline(engine, 1024, {});
    REQUIRE(engine.track_midi_fx_chain(0)->modulated());
    REQUIRE(engine.remove_modulation(0, track_fx_address(0, 0, offset), false) == ModResult::ok);
    REQUIRE(engine.remove_modulation(0, midi_fx_address(0, 0, OffsetMidiEffect::offset), false) == ModResult::ok);
    (void)pun::test::render_offline(engine, 1024, {});
    CHECK_FALSE(engine.track_midi_fx_chain(0)->modulated());
    OfflineRenderOptions o;
    o.script.push_back({engine.sample_time() + 100, Command::make_note_on(69, 1.0f, 0, 0)});
    const AudioBuffer b = pun::test::render_offline(engine, 9600, o);
    const double hz = pun::test::estimate_frequency(std::span<const float>(b.channels[0]).subspan(1000, 3600), rate);
    CHECK(hz == Approx(440.0).epsilon(0.01)); // no offset
    double mean = 0.0;
    for (std::size_t i = 1000; i < 1000 + 4364; ++i) { // 40 cycles
        mean += b.channels[0][i];
    }
    CHECK(std::abs(mean / 4364.0) < 0.01); // no DC
}

TEST_CASE("modulation fx: TRACK FX and MIDI FX modulation neither allocate nor lock on the audio thread",
          "[modulation][fx][engine][realtime][rt-guard]")
{
    if constexpr (pun::engine::audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        EngineConfig config = manual_config();
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        engine.prepare(rate, 512);
        pun::test::publish_a440(engine, short_envelope());
        REQUIRE(engine.set_track_fx(0, 0, EffectType::filter));
        REQUIRE(engine.set_track_fx(0, 1, EffectType::tremolo));
        REQUIRE(engine.set_track_fx(0, 2, EffectType::distortion));
        REQUIRE(engine.set_track_fx(0, 3, EffectType::bitcrusher));
        // Slots 5-8 too (ADR 0245): all 8 full and modulated.
        REQUIRE(engine.set_track_fx(0, 4, EffectType::lofi));
        REQUIRE(engine.set_track_fx(0, 5, EffectType::autopan));
        REQUIRE(engine.set_track_fx(0, 6, EffectType::filter));
        REQUIRE(engine.set_track_fx(0, 7, EffectType::tremolo));
        REQUIRE(engine.set_track_midi_fx(0, 0, MidiFxType::chord));
        REQUIRE(engine.set_track_midi_fx(0, 1, MidiFxType::arp));
        REQUIRE(engine.set_track_midi_fx(0, 2, MidiFxType::offset));
        ModulatorSettings lfo = pun::engine::default_modulator_settings(ModType::lfo);
        REQUIRE(engine.set_modulator(1, lfo) == ModResult::ok);
        for (int round = 0; round < 48; ++round) {
            const auto fs = static_cast<std::size_t>((round * 3) % 8); // TRACK FX slot 0-7
            const auto s = static_cast<std::size_t>(round % 4);        // MIDI FX slot 0-3
            const auto p = static_cast<std::size_t>(round % 9);
            const auto m = static_cast<std::uint8_t>(round % 2);
            switch (round % 4) {
            case 0: REQUIRE(engine.set_modulator(0, macro(0.1f * static_cast<float>(round % 10))) == ModResult::ok); break;
            case 1:
                REQUIRE(engine.assign_modulation(assign(m, track_fx_address(0, fs, p), 0.4f)) == ModResult::ok);
                REQUIRE(engine.assign_modulation(assign(m, midi_fx_address(0, s, p), -0.4f)) == ModResult::ok);
                break;
            case 2: (void)engine.remove_modulation(m, track_fx_address(0, fs, p), false); break;
            default:
                REQUIRE(engine.assign_modulation(assign(1, track_fx_address(0, fs, track_fx_mix_param), -0.3f)) ==
                        ModResult::ok);
                break;
            }
            if (round == 20) {
                REQUIRE(engine.set_track_fx(0, 1, EffectType::pass_through)); // a type change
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
            }
        }
        CHECK(log.total() == 0);
    }
}

TEST_CASE("modulation fx: a gated STEP on OFFSET plays its gated notes on a block's first frame (issue #298)",
          "[modulation][fx][midi-fx][gate][engine]")
{
    // Steps of 1/8 at k / 15, the gate's threshold on step 5's value: steps
    // 0-4 give LOW TO (0), 5 on HIGH TO (1): +24 semitones at 0.5.
    ModulatorSettings step = pun::engine::default_modulator_settings(ModType::step);
    step.values[static_cast<std::size_t>(pun::engine::StepSetting::length)] = 1.0f;
    for (std::size_t k = 0; k < 16; ++k) {
        step.values[pun::engine::step_value_setting(k)] = static_cast<float>(k) / 15.0f;
    }
    step.values[static_cast<std::size_t>(pun::engine::GateSetting::on)] = 1.0f;
    step.values[static_cast<std::size_t>(pun::engine::GateSetting::low)] = 5.0f / 15.0f;
    step.values[static_cast<std::size_t>(pun::engine::GateSetting::high)] = 5.0f / 15.0f;
    std::vector<std::int64_t> at;
    for (std::int64_t k = 0; k < 10; ++k) {
        at.push_back(3000 + k * 12000);
    }
    const std::vector<int> notes = live_notes(0, at, 6000, BlockSizes::fixed(200), step, assign(0, {}, 0.5f));
    CHECK(notes == std::vector<int>{0, 0, 0, 0, 0, 24, 24, 24, 24, 24});
}
