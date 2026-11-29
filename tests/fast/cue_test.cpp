// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// CUE output (issue #52, ADR 0053, 0066): a cued track goes to the CUE pair
// instead of MAIN (its TRACK FX, DELAY and REVERB included: no sends since
// ADR 0245); CUE MIX blends MAIN (after the limiter,
// before the master fader) into the cue output, lined up by the limiter's
// latency; the CUE level; a render without room for the pair (2 outputs)
// has no cue and changes nothing.
//
// The tests render 4 outputs: MAIN on 0 / 1, CUE on 2 / 3.

#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/track_channel.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <vector>

using pun::engine::Command;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::Event;
using pun::engine::EventType;
using pun::engine::level_gain;
using pun::engine::MeterEvent;

namespace {

constexpr double rate = 48000.0;
constexpr std::uint32_t block = 128;
constexpr std::uint32_t ramp = 960; // 20 ms at 48 kHz (EngineConfig::channel_smoothing_ms)
constexpr std::size_t settle = ramp / block + 2;
constexpr float inf = std::numeric_limits<float>::infinity();

struct Out {
    std::vector<float> ch[4];
};

EngineConfig manual_config()
{
    EngineConfig config = pun::test::manual_pitch_cache({}, 12);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    return config;
}

std::unique_ptr<pun::engine::ProjectSnapshot> instrument(std::shared_ptr<const pun::engine::Sample> sample)
{
    return pun::test::sampler_snapshot(std::move(sample), 60, pun::test::instant_envelope());
}

// Renders `blocks` blocks into `channels` outputs (2 or 4), appending.
void render(Engine& engine, Out& out, std::size_t blocks, std::uint32_t channels = 4,
            std::vector<Event>* events = nullptr)
{
    for (std::size_t b = 0; b < blocks; ++b) {
        float* outputs[4]{};
        const std::size_t at = out.ch[0].size();
        for (std::uint32_t c = 0; c < 4; ++c) {
            out.ch[c].resize(at + block, c < channels ? -2.0f : 0.0f);
            outputs[c] = out.ch[c].data() + at;
        }
        engine.render(nullptr, 0, outputs, channels, block);
        Event e{};
        while (engine.pop_event(e)) {
            if (events != nullptr) {
                events->push_back(e);
            }
        }
    }
}

Out settled(Engine& engine, std::uint32_t channels = 4)
{
    Out out;
    render(engine, out, settle, channels);
    return out;
}

// Track 0: DC 0.5 on MAIN; track 1: DC 0.25. LIMIT off (exact levels).
// `setup` before prepare().
template <typename Setup>
std::unique_ptr<Engine> two_tracks(Setup setup)
{
    auto engine = std::make_unique<Engine>(manual_config());
    engine->set_master_limit_on(false); // exact levels (issue #51)
    setup(*engine);
    engine->prepare(rate, block);
    engine->publish(0, instrument(pun::test::dc_sample(0.5f, 96000)));
    engine->publish(1, instrument(pun::test::dc_sample(0.25f, 96000)));
    REQUIRE(engine->push_command(Command::make_note_on(60, 1.0f, 0, 0)));
    REQUIRE(engine->push_command(Command::make_note_on(60, 1.0f, 0, 1)));
    return engine;
}

float max_step(const std::vector<float>& v)
{
    float m = 0.0f;
    for (std::size_t i = 1; i < v.size(); ++i) {
        m = std::max(m, std::fabs(v[i] - v[i - 1]));
    }
    return m;
}

} // namespace

TEST_CASE("cue: defaults, ranges and refusals", "[cue]")
{
    Engine engine(manual_config());
    CHECK(engine.cue_output() == Engine::cue_output_none);
    CHECK_FALSE(engine.cue_live());
    CHECK(engine.cue_mix() == 0.3f);
    CHECK(engine.cue_level_db() == 0.0f);
    CHECK_FALSE(engine.track_cue(0));

    CHECK(engine.set_track_cue(3, true));
    CHECK(engine.track_cue(3));
    CHECK_FALSE(engine.set_track_cue(engine.track_count(), true));
    CHECK_FALSE(engine.track_cue(engine.track_count()));

    CHECK(engine.set_cue_mix(1.5f));
    CHECK(engine.cue_mix() == 1.0f);
    CHECK(engine.set_cue_mix(-1.0f));
    CHECK(engine.cue_mix() == 0.0f);
    CHECK_FALSE(engine.set_cue_mix(std::nanf("")));
    CHECK(engine.cue_mix() == 0.0f);

    CHECK(engine.set_cue_level_db(12.0f));
    CHECK(engine.cue_level_db() == 6.0f);
    CHECK(engine.set_cue_level_db(-inf));
    CHECK_FALSE(engine.set_cue_level_db(std::nanf("")));
}

TEST_CASE("cue: with 4 outputs a cued track is only on the cue pair", "[cue][engine]")
{
    const auto engine = two_tracks([](Engine& e) {
        e.set_cue_output(2);
        REQUIRE(e.set_cue_mix(0.0f)); // CUE alone
        REQUIRE(e.set_track_cue(1, true));
    });
    const Out out = settled(*engine);
    CHECK(engine->cue_live());
    CHECK(out.ch[0].back() == 0.5f); // track 0 alone: no track 1
    CHECK(out.ch[1].back() == 0.5f);
    CHECK(out.ch[2].back() == 0.25f); // track 1 alone
    CHECK(out.ch[3].back() == 0.25f);

    SECTION("several tracks on cue at once")
    {
        REQUIRE(engine->set_track_cue(0, true));
        const Out both = settled(*engine);
        CHECK(both.ch[0].back() == 0.0f);
        CHECK(both.ch[2].back() == 0.75f);
        CHECK(both.ch[3].back() == 0.75f);
    }

    SECTION("back to MAIN")
    {
        REQUIRE(engine->set_track_cue(1, false));
        const Out back = settled(*engine);
        CHECK(back.ch[0].back() == 0.75f); // 0.5 + 0.25
        CHECK(back.ch[2].back() == 0.0f);
    }
}

TEST_CASE("cue: a cued track's DELAY and REVERB go to CUE with it, none of them on MAIN", "[cue][engine]")
{
    // Issue #221 (ADR 0245): no sends; the effects are in the track's chain,
    // before its channel, so CUE takes the dry and the wet alike.
    const auto engine = two_tracks([](Engine& e) {
        e.set_cue_output(2);
        REQUIRE(e.set_cue_mix(0.0f));
        REQUIRE(e.set_track_cue(1, true));
        REQUIRE(e.set_track_fx(1, 0, pun::engine::EffectType::delay));
        REQUIRE(e.set_track_fx(1, 1, pun::engine::EffectType::reverb));
    });
    Out out;
    render(*engine, out, 4 * settle);
    CHECK(out.ch[0] == std::vector<float>(out.ch[0].size(), 0.5f)); // track 0 alone, from the first frame
    float cue = 0.0f;
    for (const float v : out.ch[2]) {
        cue = std::max(cue, std::fabs(v));
    }
    CHECK(cue > 0.01f); // the cued track through its DELAY and REVERB
}

TEST_CASE("cue: CUE MIX blends MAIN into the cue output; CUE level scales it", "[cue][engine]")
{
    const auto engine = two_tracks([](Engine& e) {
        e.set_cue_output(2);
        REQUIRE(e.set_track_cue(1, true));
    });
    Out out = settled(*engine); // the default mix: 30 % MAIN, 70 % CUE
    CHECK(out.ch[2].back() == Catch::Approx(0.3f * 0.5f + 0.7f * 0.25f).epsilon(1e-6));
    CHECK(out.ch[0].back() == 0.5f); // MAIN is unchanged by the mix

    REQUIRE(engine->set_cue_mix(1.0f));
    out = settled(*engine);
    CHECK(out.ch[2].back() == 0.5f); // MAIN alone

    REQUIRE(engine->set_cue_mix(0.5f));
    REQUIRE(engine->set_cue_level_db(-6.0f));
    out = settled(*engine);
    CHECK(out.ch[2].back() == Catch::Approx(level_gain(-6.0f) * (0.5f * 0.5f + 0.5f * 0.25f)).epsilon(1e-6));
    CHECK(out.ch[3].back() == out.ch[2].back());

    // The master fader cuts MAIN, not MAIN in the cue (it joins before the fader).
    REQUIRE(engine->set_master_level_db(-inf));
    out = settled(*engine);
    CHECK(out.ch[0].back() == 0.0f);
    CHECK(out.ch[2].back() == Catch::Approx(level_gain(-6.0f) * (0.5f * 0.5f + 0.5f * 0.25f)).epsilon(1e-6));

    // The safety clamp: never past 0 dBFS.
    REQUIRE(engine->set_cue_level_db(6.0f));
    REQUIRE(engine->set_cue_mix(0.0f));
    REQUIRE(engine->set_track_cue(0, true));
    out = settled(*engine);
    CHECK(out.ch[2].back() == 1.0f); // 0.75 x 2 clamped
}

TEST_CASE("cue: a mix move and a track moving to cue are smoothed", "[cue][engine]")
{
    const auto engine = two_tracks([](Engine& e) {
        e.set_cue_output(2);
        REQUIRE(e.set_cue_mix(0.0f));
    });
    Out out = settled(*engine);
    CHECK(out.ch[0].back() == 0.75f);
    CHECK(out.ch[2].back() == 0.0f);

    REQUIRE(engine->set_track_cue(1, true));
    out = {};
    render(*engine, out, 10);
    for (std::size_t i = 0; i < out.ch[0].size(); ++i) {
        CHECK(out.ch[0][i] + out.ch[2][i] == Catch::Approx(0.75f).epsilon(1e-6)); // a crossfade
    }
    CHECK(out.ch[0].front() > 0.74f);
    CHECK(max_step(out.ch[0]) <= 0.25f / static_cast<float>(ramp) * 1.01f);
    CHECK(max_step(out.ch[2]) <= 0.25f / static_cast<float>(ramp) * 1.01f);
    CHECK(out.ch[0].back() == 0.5f);
    CHECK(out.ch[2].back() == 0.25f);

    REQUIRE(engine->set_cue_mix(1.0f));
    out = {};
    render(*engine, out, 2);
    CHECK(max_step(out.ch[2]) <= 0.25f / static_cast<float>(block) * 1.01f); // over the block
    CHECK(out.ch[2].back() == 0.5f);
}

TEST_CASE("cue: as the pair turns live a cued track starts on CUE at once, never on MAIN", "[cue][engine]")
{
    // Both tracks cued: MAIN must stay 0 on every frame
    // of every block the pair is live, from the first one (issue #73).
    const auto engine = two_tracks([](Engine& e) {
        e.set_cue_output(2);
        REQUIRE(e.set_cue_mix(0.0f));
        REQUIRE(e.set_track_cue(0, true));
        REQUIRE(e.set_track_cue(1, true));
    });
    const auto silent_main = [](const Out& o) {
        return *std::max_element(o.ch[0].begin(), o.ch[0].end()) == 0.0f &&
               *std::min_element(o.ch[0].begin(), o.ch[0].end()) == 0.0f &&
               *std::max_element(o.ch[1].begin(), o.ch[1].end()) == 0.0f &&
               *std::min_element(o.ch[1].begin(), o.ch[1].end()) == 0.0f;
    };
    Out first;
    render(*engine, first, settle);
    CHECK(silent_main(first)); // device start
    CHECK(first.ch[2].back() == 0.75f);

    SECTION("a device restart (prepare again) with the cued tracks sounding")
    {
        Out before;
        render(*engine, before, settle, 2); // the pair gone for a while: on MAIN
        CHECK(before.ch[0].back() == 0.75f);
        engine->prepare(rate, block); // stops the voices: play them again
        REQUIRE(engine->push_command(Command::make_note_on(60, 1.0f, 0, 0)));
        REQUIRE(engine->push_command(Command::make_note_on(60, 1.0f, 0, 1)));
        Out after;
        render(*engine, after, settle);
        CHECK(silent_main(after));
        CHECK(after.ch[2].back() == 0.75f);
    }

    SECTION("the pair turning live mid-stream (2 outputs, then 4)")
    {
        Out before;
        render(*engine, before, settle, 2);
        CHECK(before.ch[0].back() == 0.75f); // on MAIN
        Out after;
        render(*engine, after, settle);
        CHECK(silent_main(after));
        CHECK(after.ch[2].back() == 0.75f);
        }

    SECTION("switching CUE off and on while live still crossfades")
    {
        REQUIRE(engine->set_track_cue(0, false));
        Out off;
        render(*engine, off, settle);
        CHECK(off.ch[0].front() < 0.01f);
        CHECK(max_step(off.ch[0]) <= 0.5f / static_cast<float>(ramp) * 1.01f);
        CHECK(off.ch[0].back() == 0.5f);
        REQUIRE(engine->set_track_cue(0, true));
        Out on;
        render(*engine, on, settle);
        CHECK(max_step(on.ch[0]) <= 0.5f / static_cast<float>(ramp) * 1.01f);
        CHECK(on.ch[0].back() == 0.0f);
    }
}

TEST_CASE("cue: without room for the pair (2 outputs) cue is unavailable and changes nothing", "[cue][engine]")
{
    const auto plain = two_tracks([](Engine&) {});
    const auto cued = two_tracks([](Engine& e) {
        e.set_cue_output(2);
        REQUIRE(e.set_track_cue(1, true));
        REQUIRE(e.set_track_cue(0, true));
    });
    Out a;
    Out b;
    render(*plain, a, settle + 4, 2);
    render(*cued, b, settle + 4, 2);
    CHECK_FALSE(cued->cue_live());
    CHECK(a.ch[0] == b.ch[0]); // bit-identical: the cued tracks stay on MAIN
    CHECK(a.ch[1] == b.ch[1]);
    CHECK(b.ch[0].back() == 0.75f);

    SECTION("no pair set, or a pair that overlaps MAIN: channels 2 / 3 are silent")
    {
        Out c;
        cued->set_cue_output(Engine::cue_output_none);
        render(*cued, c, settle + 4, 4);
        CHECK_FALSE(cued->cue_live());
        CHECK(c.ch[0] == std::vector<float>(c.ch[0].size(), 0.75f));
        CHECK(*std::max_element(c.ch[2].begin(), c.ch[2].end()) == 0.0f);
        cued->set_cue_output(1);
        Out d;
        render(*cued, d, 4, 4);
        CHECK_FALSE(cued->cue_live());
        CHECK(*std::max_element(d.ch[2].begin(), d.ch[2].end()) == 0.0f);
    }
}

TEST_CASE("cue: the cued tracks are delayed by MAIN's limiter latency, so CUE MIX lines up", "[cue][engine]")
{
    // The same sine on track 0 (MAIN) and track 1 (CUE), LIMIT on (its
    // default 64-frame latency; quiet material comes out bit for bit, late):
    // with the mix at 0.5 the cue output is 0.5 x MAIN + 0.5 x the cued
    // copy, which equals MAIN exactly when the two line up.
    Engine engine(manual_config());
    engine.set_cue_output(2);
    REQUIRE(engine.set_cue_mix(0.5f));
    REQUIRE(engine.set_track_cue(1, true));
    engine.prepare(rate, block);
    REQUIRE(engine.output_latency() == 64);
    const auto sine = pun::test::sine_sample(997.0, rate, 1.0, 0.25);
    engine.publish(0, instrument(sine));
    engine.publish(1, instrument(sine));
    REQUIRE(engine.push_command(Command::make_note_on(60, 1.0f, 0, 0)));
    REQUIRE(engine.push_command(Command::make_note_on(60, 1.0f, 0, 1)));
    Out out;
    render(engine, out, 40);
    float main_peak = 0.0f;
    float diff = 0.0f;
    for (std::size_t i = 2 * ramp; i < out.ch[0].size(); ++i) { // after track 1 moved to CUE
        main_peak = std::max(main_peak, std::fabs(out.ch[0][i]));
        diff = std::max(diff, std::fabs(out.ch[2][i] - out.ch[0][i]));
    }
    CHECK(main_peak > 0.2f);
    CHECK(diff < 1e-6f);
    for (std::size_t i = 0; i < 64; ++i) {
        CHECK(out.ch[2][i] == 0.0f); // the cued copy is late too
    }

    SECTION("a latency change lines it up again")
    {
        REQUIRE(engine.set_master_limit_param(pun::engine::LimitParam::lookahead, 3.0f));
        Out more;
        render(engine, more, 60);
        REQUIRE(engine.output_latency() == 144 + 16);
        const std::size_t from = more.ch[0].size() - 20 * block;
        float d = 0.0f;
        for (std::size_t i = from; i < more.ch[0].size(); ++i) {
            d = std::max(d, std::fabs(more.ch[2][i] - more.ch[0][i]));
        }
        CHECK(d < 1e-6f);
    }
}

TEST_CASE("cue: the cue output posts a meter on cue_channel while live", "[cue][engine]")
{
    const auto engine = two_tracks([](Engine& e) {
        e.set_cue_output(2);
        REQUIRE(e.set_cue_mix(0.0f));
        REQUIRE(e.set_track_cue(1, true));
    });
    std::vector<Event> events;
    Out out;
    render(*engine, out, settle + 20, 4, &events);
    float last = -1.0f;
    for (const Event& e : events) {
        if (e.type == EventType::meter && e.payload.meter.is_cue()) {
            last = e.payload.meter.left;
        }
    }
    CHECK(last == 0.25f);
}

TEST_CASE("cue: tracks moving on and off cue don't allocate or lock on the audio thread",
          "[cue][engine][realtime][rt-guard]")
{
    if constexpr (pun::engine::audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        EngineConfig config = manual_config();
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        engine.set_cue_output(2);
        engine.prepare(rate, block);
        for (std::size_t t = 0; t < engine.track_count(); ++t) {
            engine.publish(t, instrument(pun::test::dc_sample(0.01f * static_cast<float>(t + 1), 96000)));
            REQUIRE(engine.push_command(Command::make_note_on(60, 1.0f, 0, static_cast<std::uint8_t>(t))));
            if (t % 2 == 0) { // a DELAY that goes to CUE with its track (a send until issue #221)
                REQUIRE(engine.set_track_fx(t, 0, pun::engine::EffectType::delay));
            }
        }
        Out out;
        std::vector<Event> events;
        for (int round = 0; round < 40; ++round) {
            for (std::size_t t = 0; t < engine.track_count(); ++t) {
                REQUIRE(engine.set_track_cue(t, (round + static_cast<int>(t)) % 3 == 0));
            }
            REQUIRE(engine.set_cue_mix(static_cast<float>(round % 5) / 4.0f));
            REQUIRE(engine.set_cue_level_db(-static_cast<float>(round % 7)));
            REQUIRE(engine.set_master_limit_param(pun::engine::LimitParam::lookahead,
                                                  static_cast<float>(round % 3)));
            engine.set_cue_output(round % 9 == 0 ? Engine::cue_output_none : 2);
            render(engine, out, 3, round % 11 == 0 ? 2 : 4, &events);
        }
        for (const float v : out.ch[2]) {
            REQUIRE(std::isfinite(v));
        }
        CHECK(log.total() == 0);
    } else {
        SUCCEED("guard compiled out in release builds");
    }
}
