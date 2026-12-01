// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// COMP's KEY from another track (issue #256, ADR 0300): the key is the key
// track's audio after its TRACK FX chain, before its channel (a MUTED key
// track still keys), heard on the same block (key tracks render first); a
// KEY cycle is stable and one block late; a modulated chain reads the key at
// its sub-block; a move crossfade keys both instances; deleting the key
// track sets KEY back to SELF and DUPLICATE keeps the copy's KEY; and the
// audio thread allocates and locks nothing.

#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/comp_effect.hpp>
#include <pun/engine/effect.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/fx_chain.hpp>
#include <pun/engine/mod_params.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <utility>
#include <vector>

using pun::engine::Command;
using pun::engine::CompEffect;
using pun::engine::EffectParams;
using pun::engine::EffectType;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::Event;
using pun::engine::FxChain;
using pun::engine::FxKeys;
using pun::engine::FxScratch;

namespace {

using C = CompEffect;

constexpr double rate = 48000.0;
constexpr std::uint32_t block = 128;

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

void publish_dc(Engine& engine, std::size_t track, float value, std::size_t frames)
{
    engine.publish(track, pun::test::sampler_snapshot(pun::test::dc_sample(value, frames), 60,
                                                      pun::test::instant_envelope()));
}

void play(Engine& engine, std::size_t track, std::uint32_t offset = 0)
{
    REQUIRE(engine.push_command(Command::make_note_on(60, 1.0f, offset, static_cast<std::uint8_t>(track))));
}

// A COMP in `slot` of `track`: Thresh -30 dB, Ratio 4, no knee, Attack
// 0.1 ms, Release 50 ms, KEY `key` (0 SELF, 1..16 T1..T16).
void keyed_comp(Engine& engine, std::size_t track, std::size_t slot, int key)
{
    REQUIRE(engine.set_track_fx(track, slot, EffectType::comp));
    REQUIRE(engine.set_track_fx_param(track, slot, C::thresh, -30.0f));
    REQUIRE(engine.set_track_fx_param(track, slot, C::ratio, 4.0f));
    REQUIRE(engine.set_track_fx_param(track, slot, C::knee, 0.0f));
    REQUIRE(engine.set_track_fx_param(track, slot, C::attack, 0.1f));
    REQUIRE(engine.set_track_fx_param(track, slot, C::release, 50.0f));
    REQUIRE(engine.set_track_fx_param(track, slot, C::key, static_cast<float>(key)));
}

// The reduction now (dB) of the COMP in `slot` of `track` (the instance in use).
float gr(Engine& engine, std::size_t track, std::size_t slot)
{
    const auto u = engine.track_fx_chain(track)->unit(slot);
    REQUIRE(u != nullptr);
    return static_cast<const C&>(*u->instance[u->live]).gain_reduction_db();
}

std::unique_ptr<Engine> prepared_engine()
{
    auto engine = std::make_unique<Engine>(manual_config());
    engine->set_master_limit_on(false);
    engine->prepare(rate, block);
    return engine;
}

// The reduction a 0.8 DC key gives the COMPs above: 0.75 x (-1.94 + 30) dB.
const float kick_gr = 0.75f * (db(0.8f) + 30.0f);

} // namespace

TEST_CASE("comp key: a kick on a later track ducks a pad on the same block", "[fx][comp][key][engine]")
{
    for (const bool modulated : {false, true}) {
        CAPTURE(modulated);
        auto engine = prepared_engine();
        // The pad on track 1 (T1), the kick on track 4 (T4): without the
        // render order the pad's chain would run first and hear the kick a
        // block late.
        publish_dc(*engine, 0, 0.1f, 960000);
        publish_dc(*engine, 3, 0.8f, 2400);
        keyed_comp(*engine, 0, 0, 4);
        if (modulated) {
            // An LFO on the COMP's Makeup: the chain runs sub-block by
            // sub-block, each reading the key at its own frame.
            using namespace pun::engine;
            ModulatorSettings s = default_modulator_settings(ModType::lfo);
            s.values[static_cast<std::size_t>(LfoSetting::rate_mode)] = static_cast<float>(LfoRateMode::free);
            s.values[static_cast<std::size_t>(LfoSetting::free_hz)] = 3.0f;
            s.values[static_cast<std::size_t>(LfoSetting::phase_deg)] = 90.0f;
            REQUIRE(engine->set_modulator(0, s) == ModResult::ok);
            ModAssignment a;
            a.modulator = 0;
            a.target = track_fx_address(0, 0, C::makeup);
            a.from = -0.1f;
            a.to = 0.1f;
            REQUIRE(engine->assign_modulation(a) == ModResult::ok);
        }
        play(*engine, 0);
        std::vector<float> l;
        std::vector<float> r;
        for (int b = 0; b < 40; ++b) { // the COMP faded in, the key silent
            render(*engine, l, r);
        }
        CHECK(gr(*engine, 0, 0) == 0.0f); // the pad alone (-20 dBFS) would reduce: the key is T4's silence
        // The kick from the middle of the next block: the pad's COMP reduces
        // within that block.
        play(*engine, 3, block / 2);
        render(*engine, l, r);
        std::printf("comp key (%s): the kick's block ends with %.3f dB of reduction on the pad (want %.3f)\n",
                    modulated ? "modulated" : "plain", static_cast<double>(gr(*engine, 0, 0)),
                    static_cast<double>(kick_gr));
        CHECK(gr(*engine, 0, 0) == Catch::Approx(kick_gr).margin(0.05f));
        // The kick ends: the pad comes back.
        for (int b = 0; b < 200; ++b) {
            render(*engine, l, r);
        }
        CHECK(gr(*engine, 0, 0) < 0.05f);
    }
}

TEST_CASE("comp key: a MUTED key track still keys (the key is before its channel)", "[fx][comp][key][engine]")
{
    auto engine = prepared_engine();
    publish_dc(*engine, 2, 0.1f, 960000); // the pad on T3
    publish_dc(*engine, 0, 0.8f, 2400);   // the kick on T1, MUTED, its Level down too
    REQUIRE(engine->set_track_mute(0, true));
    REQUIRE(engine->set_track_level(0, -40.0f));
    keyed_comp(*engine, 2, 0, 1);
    play(*engine, 2);
    std::vector<float> l;
    std::vector<float> r;
    for (int b = 0; b < 40; ++b) {
        render(*engine, l, r);
    }
    const float dry = l[block - 1];
    REQUIRE(dry > 0.0f);
    CHECK(gr(*engine, 2, 0) == 0.0f);
    play(*engine, 0);
    render(*engine, l, r);
    // MAIN is the pad alone (the kick muted), ducked from the kick's first frames.
    const float ducked = db(l[block - 1] / dry);
    std::printf("comp key: the pad under a muted kick %.3f dB (want %.3f)\n", static_cast<double>(ducked),
                static_cast<double>(-kick_gr));
    CHECK(ducked == Catch::Approx(-kick_gr).margin(0.05f));
    CHECK(gr(*engine, 2, 0) == Catch::Approx(kick_gr).margin(0.05f));

    // KEY back to SELF: the pad's own level (-20 dBFS) keys it, 0.75 x 10 dB.
    REQUIRE(engine->set_track_fx_param(2, 0, C::key, 0.0f));
    for (int b = 0; b < 200; ++b) {
        render(*engine, l, r);
    }
    CHECK(gr(*engine, 2, 0) == Catch::Approx(0.75f * (db(0.1f) + 30.0f)).margin(0.05f));
}

TEST_CASE("comp key: a KEY on its own track is SELF; a key track's TRACK FX shape the key", "[fx][comp][key][engine]")
{
    auto engine = prepared_engine();
    publish_dc(*engine, 0, 0.1f, 960000);
    publish_dc(*engine, 1, 0.8f, 960000);
    keyed_comp(*engine, 0, 0, 1); // T1 on T1: SELF
    keyed_comp(*engine, 1, 0, 0); // the key track's own COMP, SELF, before its key
    REQUIRE(engine->set_track_fx_param(1, 0, C::thresh, -60.0f));
    REQUIRE(engine->set_track_fx_param(1, 0, C::ratio, 20.0f));
    keyed_comp(*engine, 0, 1, 2); // the pad's second COMP keyed from T2's chain output
    play(*engine, 0);
    play(*engine, 1);
    std::vector<float> l;
    std::vector<float> r;
    for (int b = 0; b < 200; ++b) {
        render(*engine, l, r);
    }
    CHECK(gr(*engine, 0, 0) == Catch::Approx(0.75f * (db(0.1f) + 30.0f)).margin(0.05f));
    // T2's chain takes its 0.8 DC down to -60 + (-1.94 + 60) / 20 dBFS: under
    // the pad's second COMP's threshold, so no reduction (its bus before the
    // chain would give kick_gr).
    CHECK(gr(*engine, 1, 0) > 50.0f);
    CHECK(gr(*engine, 0, 1) == 0.0f);
}

TEST_CASE("comp key: a KEY cycle is stable, the track rendered first one block late", "[fx][comp][key][engine]")
{
    auto engine = prepared_engine();
    publish_dc(*engine, 0, 0.8f, 960000);
    publish_dc(*engine, 1, 0.8f, 960000);
    keyed_comp(*engine, 0, 0, 2); // T1 keyed from T2
    keyed_comp(*engine, 1, 0, 1); // T2 keyed from T1: a cycle
    play(*engine, 0);
    std::vector<float> l;
    std::vector<float> r;
    for (int b = 0; b < 40; ++b) {
        render(*engine, l, r);
    }
    CHECK(gr(*engine, 0, 0) == 0.0f); // T2 silent
    // T2 starts. T1 runs first (the lowest track on the cycle): it hears
    // T2's last block, silent, so it reduces from the next block on; T2
    // hears T1 on the same block.
    play(*engine, 1);
    render(*engine, l, r);
    CHECK(gr(*engine, 0, 0) == 0.0f);
    CHECK(gr(*engine, 1, 0) == Catch::Approx(kick_gr).margin(0.05f));
    render(*engine, l, r);
    CHECK(gr(*engine, 0, 0) > 1.0f);
    // Stable: settles, finite, nothing runs away.
    std::vector<float> last;
    for (int b = 0; b < 2000; ++b) {
        render(*engine, l, r);
        for (const float v : l) {
            REQUIRE(std::isfinite(v));
        }
        if (b == 1998) {
            last = l;
        }
    }
    // Each keyed from the other's output: the fixed point of
    // GR = 0.75 x (-1.94 - GR + 30), the same on both.
    const float settled = 0.75f * (db(0.8f) + 30.0f) / 1.75f;
    std::printf("comp key: a cycle settles at %.3f / %.3f dB (want %.3f)\n", static_cast<double>(gr(*engine, 0, 0)),
                static_cast<double>(gr(*engine, 1, 0)), static_cast<double>(settled));
    CHECK(gr(*engine, 0, 0) == Catch::Approx(settled).margin(0.05f));
    CHECK(gr(*engine, 1, 0) == Catch::Approx(settled).margin(0.05f));
    for (std::size_t i = 0; i < block; ++i) {
        CHECK(l[i] == Catch::Approx(last[i]).margin(1e-6));
    }
    CHECK(l[block - 1] > 0.0f);

    // A longer cycle with a track hanging off it: T3 keyed from T4, T4 from
    // T5, T5 from T4; T3 isn't on the cycle, so it hears T4's same block.
    publish_dc(*engine, 2, 0.1f, 960000);
    publish_dc(*engine, 3, 0.8f, 960000);
    publish_dc(*engine, 4, 0.8f, 960000);
    keyed_comp(*engine, 2, 0, 4);
    keyed_comp(*engine, 3, 0, 5);
    keyed_comp(*engine, 4, 0, 4);
    play(*engine, 2);
    play(*engine, 4);
    for (int b = 0; b < 40; ++b) {
        render(*engine, l, r);
    }
    CHECK(gr(*engine, 2, 0) == 0.0f);
    CHECK(gr(*engine, 4, 0) == 0.0f);
    play(*engine, 3);
    render(*engine, l, r);
    // T4 runs first on its cycle (T5's last block keys it); T3 and T5 hear
    // T4 (after its chain, ducked) on the same block.
    CHECK(gr(*engine, 3, 0) == Catch::Approx(kick_gr).margin(0.05f));
    CHECK(gr(*engine, 2, 0) > 1.0f);
    CHECK(gr(*engine, 4, 0) > 1.0f);
}

TEST_CASE("comp key: a modulated chain reads the key at its sub-block; a move keys both instances",
          "[fx][comp][key]")
{
    // The key buffers: track 0 (the chain's own) and track 1, one block each.
    std::vector<float> own(block, 0.0f);
    std::vector<float> key(block, 0.0f);
    std::vector<float> silence(block, 0.0f);
    const float* lefts[] = {own.data(), key.data()};
    const float* rights[] = {own.data(), key.data()};
    FxKeys keys{lefts, rights, 2, silence.data(), 0, 0};

    SECTION("sub-blocks")
    {
        // Each block's key is silent for its first half, 0 dBFS for its
        // second: read at frame 0 for every sub-block, there'd be no reduction.
        std::fill(key.begin() + block / 2, key.end(), 1.0f);
        const auto run = [&](std::uint32_t step) {
            FxChain chain(16, 0);
            FxScratch scratch;
            scratch.prepare(block);
            chain.prepare(rate, block, 960);
            REQUIRE(chain.set(0, EffectType::comp));
            REQUIRE(chain.set_param(0, C::thresh, -30.0f));
            REQUIRE(chain.set_param(0, C::knee, 0.0f));
            REQUIRE(chain.set_param(0, C::attack, 0.1f));
            REQUIRE(chain.set_param(0, C::release, 2000.0f));
            REQUIRE(chain.set_param(0, C::key, 2.0f));
            std::vector<float> zeros(pun::engine::fx_mod_size, 0.0f);
            std::vector<float> l(block * 40, 0.05f);
            std::vector<float> r(block * 40, 0.05f);
            for (std::size_t at = 0; at < l.size(); at += step) {
                FxKeys k = keys;
                k.offset = static_cast<std::uint32_t>(at % block);
                (void)chain.process(l.data() + at, r.data() + at, step, true, scratch, {},
                                    step < block ? zeros.data() : nullptr, &k);
            }
            const auto u = chain.unit(0);
            return std::make_pair(l, static_cast<const C&>(*u->instance[u->live]).gain_reduction_db());
        };
        const auto [whole, whole_gr] = run(block);
        const auto [subs, subs_gr] = run(32);
        CHECK(whole_gr == Catch::Approx(22.5f).margin(0.05f));
        CHECK(subs_gr == whole_gr);
        double worst = 0.0;
        for (std::size_t i = 0; i < whole.size(); ++i) {
            worst = std::max(worst, std::fabs(static_cast<double>(whole[i]) - subs[i]));
        }
        CHECK(worst < 1e-6);
    }

    SECTION("a move crossfade")
    {
        // Slot 0 keyed from track 1 (0 dBFS DC), slot 1 a COMP on SELF that
        // never reduces; the input at -36 dBFS (under the threshold: SELF
        // gives nothing). Swapping them crossfades the old order (first
        // instances) into the new (second instances): both keyed, the
        // reduction holds all through.
        std::fill(key.begin(), key.end(), 1.0f);
        FxChain chain(16, 0);
        FxScratch scratch;
        scratch.prepare(block);
        chain.prepare(rate, block, 960);
        REQUIRE(chain.set(0, EffectType::comp));
        REQUIRE(chain.set_param(0, C::thresh, -30.0f));
        REQUIRE(chain.set_param(0, C::knee, 0.0f));
        REQUIRE(chain.set_param(0, C::attack, 0.1f));
        REQUIRE(chain.set_param(0, C::release, 20.0f));
        REQUIRE(chain.set_param(0, C::key, 2.0f));
        REQUIRE(chain.set(1, EffectType::comp));
        REQUIRE(chain.set_param(1, C::thresh, 0.0f));
        REQUIRE(chain.set_param(1, C::knee, 0.0f));
        const float x = std::pow(10.0f, -36.0f / 20.0f);
        std::vector<float> l(block, x);
        std::vector<float> r(block, x);
        for (int b = 0; b < 100; ++b) {
            std::fill(l.begin(), l.end(), x);
            std::fill(r.begin(), r.end(), x);
            (void)chain.process(l.data(), r.data(), block, true, scratch, {}, nullptr, &keys);
        }
        REQUIRE(db(l.back() / x) == Catch::Approx(-22.5f).margin(1e-3));
        REQUIRE(chain.move(1, -1));
        bool crossfaded = false;
        double worst = 0.0;
        for (int b = 0; b < 40; ++b) {
            std::fill(l.begin(), l.end(), x);
            std::fill(r.begin(), r.end(), x);
            (void)chain.process(l.data(), r.data(), block, true, scratch, {}, nullptr, &keys);
            crossfaded = crossfaded || chain.crossfading();
            for (const float v : l) {
                worst = std::max(worst, std::fabs(static_cast<double>(db(v / x)) + 22.5));
            }
        }
        CHECK(crossfaded);
        CHECK_FALSE(chain.crossfading());
        std::printf("comp key: across a move, the reduction off by at most %.4f dB\n", worst);
        CHECK(worst < 0.01);
        // Without keys, the same chain runs on SELF: no reduction.
        for (int b = 0; b < 200; ++b) {
            std::fill(l.begin(), l.end(), x);
            std::fill(r.begin(), r.end(), x);
            (void)chain.process(l.data(), r.data(), block, true, scratch);
        }
        CHECK(l.back() == Catch::Approx(x).epsilon(1e-4));
    }
}

TEST_CASE("comp key: deleting the key track sets KEY back to SELF; DUPLICATE keeps the copy's KEY",
          "[fx][comp][key][engine]")
{
    auto engine = prepared_engine();
    for (const std::size_t t : {std::size_t{0}, std::size_t{1}, std::size_t{5}}) {
        publish_dc(*engine, t, 0.1f, 48000);
    }
    keyed_comp(*engine, 0, 0, 3); // T1 keyed from T3
    keyed_comp(*engine, 5, 2, 3); // T6 slot 3 keyed from T3
    keyed_comp(*engine, 1, 0, 4); // T2 keyed from T4
    keyed_comp(*engine, 1, 1, 0); // T2 SELF
    const auto key_of = [&](std::size_t t, std::size_t s) {
        return C::key_track(engine->track_fx(t).slots[s].params);
    };
    // DUPLICATE T1 to T8: the copy keys from T3 too.
    const auto dup = engine->duplicate_track(0, 7);
    REQUIRE(dup.ok);
    CHECK(engine->track_fx(7).slots[0].type == EffectType::comp);
    CHECK(key_of(7, 0) == 3);
    CHECK(key_of(0, 0) == 3);
    // Deleting T3: every COMP keyed from it goes back to SELF; the others stay.
    REQUIRE(engine->reset_track(2));
    CHECK(key_of(0, 0) == C::key_self);
    CHECK(key_of(5, 2) == C::key_self);
    CHECK(key_of(7, 0) == C::key_self);
    CHECK(key_of(1, 0) == 4);
    CHECK(key_of(1, 1) == C::key_self);
    // Deleting a keyed track itself: its chain goes, the others' KEYs stay.
    REQUIRE(engine->reset_track(1));
    CHECK(engine->track_fx(1).slots[0].type == EffectType::none);
}

TEST_CASE("comp key: keys, cycles, moves and KEY changes don't allocate or lock on the audio thread",
          "[fx][comp][key][engine][realtime][rt-guard]")
{
    if constexpr (pun::engine::audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        EngineConfig config = manual_config();
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        engine.prepare(rate, block);
        const std::size_t tracks = engine.track_count();
        for (std::size_t t = 0; t < tracks; ++t) {
            publish_dc(engine, t, 0.1f + 0.05f * static_cast<float>(t % 5), 96000);
            REQUIRE(engine.push_command(Command::make_note_on(60, 1.0f, 0, static_cast<std::uint8_t>(t))));
            for (std::size_t s = 0; s < 3; ++s) {
                REQUIRE(engine.set_track_fx(t, s, EffectType::comp));
                REQUIRE(engine.set_track_fx_param(t, s, C::thresh, -40.0f));
                REQUIRE(engine.set_track_fx_param(t, s, C::key_hpf, s == 1 ? 120.0f : 20.0f));
                // A chain, a cycle (T1 <-> T2), keys past the tracks there are.
                REQUIRE(engine.set_track_fx_param(t, s, C::key, static_cast<float>((t + s * 5 + 1) % 17)));
            }
        }
        if (tracks >= 2) {
            REQUIRE(engine.set_track_fx_param(0, 0, C::key, 2.0f));
            REQUIRE(engine.set_track_fx_param(1, 0, C::key, 1.0f));
        }
        // An LFO on a COMP's Thresh: that chain runs sub-block by sub-block.
        {
            using namespace pun::engine;
            ModulatorSettings s = default_modulator_settings(ModType::lfo);
            s.values[static_cast<std::size_t>(LfoSetting::rate_mode)] = static_cast<float>(LfoRateMode::free);
            s.values[static_cast<std::size_t>(LfoSetting::free_hz)] = 5.0f;
            REQUIRE(engine.set_modulator(0, s) == ModResult::ok);
            ModAssignment a;
            a.modulator = 0;
            a.target = track_fx_address(1, 1, C::thresh);
            a.from = -0.2f;
            a.to = 0.2f;
            REQUIRE(engine.assign_modulation(a) == ModResult::ok);
        }
        std::vector<float> l;
        std::vector<float> r;
        for (int round = 0; round < 40; ++round) {
            for (std::size_t t = 0; t < tracks; ++t) {
                const auto k = static_cast<std::size_t>(round * 7 + static_cast<int>(t) * 3);
                (void)engine.set_track_fx_param(t, k % 3, C::key, static_cast<float>(k % 17));
                (void)engine.set_track_fx_on(t, (k + 1) % 3, k % 5 != 0);
                (void)engine.set_track_mute(t, k % 4 == 0);
                if (k % 6 == 0) {
                    (void)engine.move_track_fx(t, k % 2, 1);
                }
                if (k % 11 == 0) {
                    REQUIRE(engine.push_command(Command::make_note_on(60, 1.0f, 17, static_cast<std::uint8_t>(t))));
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
