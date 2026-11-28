// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// SOLO (issue #176, ADR 0203): while any track is soloed, every track not
// soloed is silent on MAIN and its sends are cut, with MUTE's fade; solos
// add up; a muted track stays silent soloed or not; the returns play on; a
// cued track goes to CUE whatever solo says. Saved in the set (a change
// bumps the revision); a reset track loses its solo.
//
// Three DC tracks (exact levels, LIMIT off, the returns pass-through):
// track 0 at 0.5, track 1 at 0.25, track 2 at 0.125.

#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/set_state.hpp>
#include <pun/engine/track_channel.hpp>
#include <pun/engine/track_send.hpp>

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
using pun::engine::SendTap;
using pun::engine::SetState;

namespace {

constexpr double rate = 48000.0;
constexpr std::uint32_t block = 128;
constexpr std::uint32_t ramp = 960; // 20 ms at 48 kHz (EngineConfig::channel_smoothing_ms)
constexpr std::size_t settle = ramp / block + 2;
constexpr std::size_t send_a = 0;
constexpr std::size_t send_b = 1;
constexpr float values[] = {0.5f, 0.25f, 0.125f};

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

void render(Engine& engine, Out& out, std::size_t blocks, std::uint32_t channels = 2)
{
    for (std::size_t b = 0; b < blocks; ++b) {
        float* outputs[4]{};
        const std::size_t at = out.ch[0].size();
        for (std::uint32_t c = 0; c < 4; ++c) {
            out.ch[c].resize(at + block, 0.0f);
            outputs[c] = out.ch[c].data() + at;
        }
        engine.render(nullptr, 0, outputs, channels, block);
        Event e{};
        while (engine.pop_event(e)) {
        }
    }
}

Out settled(Engine& engine, std::uint32_t channels = 2)
{
    Out out;
    render(engine, out, settle, channels);
    return out;
}

// The three DC tracks sounding; `setup` runs before prepare().
template <typename Setup>
std::unique_ptr<Engine> three_tracks(Setup setup)
{
    auto engine = std::make_unique<Engine>(manual_config());
    engine->set_return_delay_on(false);
    engine->set_return_reverb_on(false);
    engine->set_master_limit_on(false); // exact levels (issue #51)
    setup(*engine);
    engine->prepare(rate, block);
    for (std::size_t t = 0; t < 3; ++t) {
        engine->publish(t, pun::test::sampler_snapshot(pun::test::dc_sample(values[t], 96000), 60,
                                                       pun::test::instant_envelope()));
        REQUIRE(engine->push_command(Command::make_note_on(60, 1.0f, 0, static_cast<std::uint8_t>(t))));
    }
    return engine;
}

std::unique_ptr<Engine> three_tracks()
{
    return three_tracks([](Engine&) {});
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

TEST_CASE("solo: the flag, its count and the refusals", "[solo]")
{
    Engine engine(manual_config());
    CHECK_FALSE(engine.track_solo(0));
    CHECK_FALSE(engine.any_track_solo());
    CHECK(engine.set_track_solo(3, true));
    CHECK(engine.track_solo(3));
    CHECK(engine.any_track_solo());
    CHECK(engine.set_track_solo(3, true)); // again: still one
    CHECK(engine.set_track_solo(5, true));
    CHECK(engine.set_track_solo(3, false));
    CHECK(engine.any_track_solo()); // track 5 is left
    CHECK(engine.set_track_solo(5, false));
    CHECK_FALSE(engine.any_track_solo());
    CHECK(engine.set_track_solo(5, false)); // off again: the count stays at 0
    CHECK_FALSE(engine.any_track_solo());
    CHECK_FALSE(engine.set_track_solo(engine.track_count(), true));
    CHECK_FALSE(engine.track_solo(engine.track_count()));
    CHECK_FALSE(engine.any_track_solo());
}

TEST_CASE("solo: one soloed track is heard alone on MAIN", "[solo][engine]")
{
    const auto engine = three_tracks();
    Out out = settled(*engine);
    CHECK(out.ch[0].back() == 0.875f);

    REQUIRE(engine->set_track_solo(1, true));
    out = settled(*engine);
    CHECK(out.ch[0].back() == 0.25f);
    CHECK(out.ch[1].back() == 0.25f);

    REQUIRE(engine->set_track_solo(1, false)); // the last solo off: everything back
    out = settled(*engine);
    CHECK(out.ch[0].back() == 0.875f);
}

TEST_CASE("solo: two solos add up", "[solo][engine]")
{
    const auto engine = three_tracks();
    REQUIRE(engine->set_track_solo(0, true));
    REQUIRE(engine->set_track_solo(2, true));
    Out out = settled(*engine);
    CHECK(out.ch[0].back() == 0.625f);
    CHECK(out.ch[1].back() == 0.625f);

    REQUIRE(engine->set_track_solo(0, false)); // one left
    out = settled(*engine);
    CHECK(out.ch[0].back() == 0.125f);
}

TEST_CASE("solo: MUTE wins over SOLO", "[solo][engine]")
{
    const auto engine = three_tracks();
    REQUIRE(engine->set_track_solo(0, true));
    REQUIRE(engine->set_track_solo(1, true));
    REQUIRE(engine->set_track_mute(1, true));
    Out out = settled(*engine);
    CHECK(out.ch[0].back() == 0.5f); // track 1 soloed but muted; track 2 silenced by the solos

    REQUIRE(engine->set_track_solo(0, false)); // the only solo is a muted track: nothing heard
    out = settled(*engine);
    CHECK(out.ch[0].back() == 0.0f);

    REQUIRE(engine->set_track_solo(1, false));
    out = settled(*engine);
    CHECK(out.ch[0].back() == 0.625f); // track 1 still muted
}

TEST_CASE("solo: a silenced track's sends are cut, the returns are heard", "[solo][engine][sends]")
{
    const auto engine = three_tracks([](Engine& e) {
        REQUIRE(e.set_track_send(0, send_a, 0.0f)); // POST into return A
        REQUIRE(e.set_track_send(1, send_a, 0.0f));
        REQUIRE(e.set_track_send_tap(1, send_a, SendTap::pre)); // PRE into return A
        REQUIRE(e.set_track_send(2, send_b, 0.0f));             // POST into return B
    });
    Out out = settled(*engine);
    CHECK(out.ch[0].back() == Catch::Approx(2.0f * 0.875f));

    REQUIRE(engine->set_track_solo(0, true));
    out = {};
    render(*engine, out, 10);
    CHECK(max_step(out.ch[0]) <= 1.75f / static_cast<float>(ramp) * 1.01f); // faded, the sends too
    CHECK(out.ch[0].back() == 1.0f); // track 0 and its send through return A
    CHECK(engine->track_send(1)->gain(send_a, SendTap::pre) == 0.0f); // PRE: cut at the send
    CHECK(engine->track_send(0)->gain(send_a, SendTap::post) == 1.0f);

    SECTION("the soloed track keeps its echo")
    {
        engine->set_return_delay_on(true);
        out = {};
        render(*engine, out, 375); // 1 s: the DELAY's repeats come in
        CHECK(*std::max_element(out.ch[0].begin(), out.ch[0].end()) > 0.5f + 0.01f);
    }
    SECTION("another track soloed: its send heard through its return")
    {
        REQUIRE(engine->set_track_solo(0, false));
        REQUIRE(engine->set_track_solo(2, true));
        out = settled(*engine);
        CHECK(out.ch[0].back() == 0.25f); // track 2 and its send through return B
    }
    SECTION("the last solo off brings the sends back")
    {
        REQUIRE(engine->set_track_solo(0, false));
        out = settled(*engine);
        CHECK(out.ch[0].back() == Catch::Approx(2.0f * 0.875f));
        CHECK(engine->track_send(1)->gain(send_a, SendTap::pre) == 1.0f);
    }
}

TEST_CASE("solo: CUE is unaffected", "[solo][engine][cue]")
{
    const auto engine = three_tracks([](Engine& e) {
        e.set_cue_output(2);
        REQUIRE(e.set_cue_mix(0.0f)); // CUE alone
        REQUIRE(e.set_track_cue(1, true));
    });
    Out out = settled(*engine, 4);
    REQUIRE(engine->cue_live());
    CHECK(out.ch[0].back() == 0.625f);
    CHECK(out.ch[2].back() == 0.25f);

    REQUIRE(engine->set_track_solo(0, true)); // track 1 not soloed: still on CUE
    out = settled(*engine, 4);
    CHECK(out.ch[0].back() == 0.5f);
    CHECK(out.ch[2].back() == 0.25f);
    CHECK(out.ch[3].back() == 0.25f);

    REQUIRE(engine->set_track_cue(2, true)); // a silenced track cued: heard on CUE
    out = settled(*engine, 4);
    CHECK(out.ch[0].back() == 0.5f);
    CHECK(out.ch[2].back() == 0.375f);

    REQUIRE(engine->set_track_cue(2, false)); // back from CUE: silenced on MAIN
    out = settled(*engine, 4);
    CHECK(out.ch[0].back() == 0.5f);
    CHECK(out.ch[2].back() == 0.25f);
}

TEST_CASE("solo: changes fade like MUTE, without a click", "[solo][engine]")
{
    const auto engine = three_tracks([](Engine& e) {
        REQUIRE(e.set_track_level(1, -std::numeric_limits<float>::infinity())); // track 1 soloed but silent
        REQUIRE(e.set_track_level(2, -std::numeric_limits<float>::infinity()));
    });
    Out out = settled(*engine);
    CHECK(out.ch[0].back() == 0.5f);
    const float max = 0.5f / static_cast<float>(ramp) * 1.001f;

    REQUIRE(engine->set_track_solo(1, true)); // track 0 fades out
    out = {};
    render(*engine, out, 10);
    CHECK(out.ch[0].front() > 0.49f); // a fade, not a cut
    for (std::size_t i = 1; i < out.ch[0].size(); ++i) {
        CAPTURE(i);
        CHECK(out.ch[0][i] <= out.ch[0][i - 1]);
        CHECK(out.ch[0][i - 1] - out.ch[0][i] <= max);
    }
    CHECK(out.ch[0][ramp - 1] == 0.0f); // silent after 20 ms
    CHECK(out.ch[1].back() == 0.0f);

    REQUIRE(engine->set_track_solo(1, false)); // and back in
    out = {};
    render(*engine, out, 10);
    CHECK(out.ch[0].front() < 0.01f);
    for (std::size_t i = 1; i < out.ch[0].size(); ++i) {
        CHECK(out.ch[0][i] >= out.ch[0][i - 1]);
        CHECK(out.ch[0][i] - out.ch[0][i - 1] <= max);
    }
    CHECK(out.ch[0].back() == 0.5f);

    // Soloed elsewhere and back halfway: it turns round where it is.
    REQUIRE(engine->set_track_solo(2, true));
    out = {};
    render(*engine, out, 4);
    REQUIRE(engine->set_track_solo(2, false));
    render(*engine, out, 10);
    CHECK(max_step(out.ch[0]) <= max);
    CHECK(out.ch[0].back() == 0.5f);
}

TEST_CASE("solo: saved in the set and restored", "[solo][sets]")
{
    SetState captured;
    {
        const auto engine = three_tracks();
        REQUIRE(engine->set_track_solo(2, true));
        captured = engine->capture_set();
    }
    REQUIRE(captured.channels.size() > 2);
    CHECK(captured.channels[2].solo);
    CHECK_FALSE(captured.channels[0].solo);

    const auto engine = three_tracks();
    const std::uint64_t before = engine->set_revision();
    REQUIRE(engine->restore_set(captured));
    CHECK(engine->set_revision() != before);
    CHECK(engine->track_solo(2));
    CHECK(engine->any_track_solo());
    Out out = settled(*engine);
    CHECK(out.ch[0].back() == 0.125f);

    // A set without a solo clears it.
    REQUIRE(engine->restore_set(SetState{}));
    CHECK_FALSE(engine->track_solo(2));
    CHECK_FALSE(engine->any_track_solo());
}

TEST_CASE("solo: a reset track loses its solo", "[solo][engine]")
{
    const auto engine = three_tracks();
    REQUIRE(engine->set_track_solo(2, true));
    REQUIRE(engine->reset_track(2));
    CHECK_FALSE(engine->track_solo(2));
    CHECK_FALSE(engine->any_track_solo());
    const Out out = settled(*engine);
    CHECK(out.ch[0].back() == 0.75f); // tracks 0 and 1 heard again; track 2 has no sound
}

TEST_CASE("solo: 16 tracks with moving solos don't allocate or lock on the audio thread",
          "[solo][engine][realtime][rt-guard]")
{
    if constexpr (pun::engine::audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        EngineConfig config = manual_config();
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        engine.prepare(rate, block);
        REQUIRE(engine.track_count() == 16);
        for (std::size_t t = 0; t < engine.track_count(); ++t) {
            engine.publish(t, pun::test::sampler_snapshot(pun::test::dc_sample(0.01f * static_cast<float>(t + 1), 96000),
                                                          60, pun::test::instant_envelope()));
            REQUIRE(engine.push_command(Command::make_note_on(60, 1.0f, 0, static_cast<std::uint8_t>(t))));
            REQUIRE(engine.set_track_send(t, t % 2, -6.0f));
        }
        engine.set_cue_output(2);
        Out out;
        for (int round = 0; round < 40; ++round) {
            for (std::size_t t = 0; t < engine.track_count(); ++t) {
                REQUIRE(engine.set_track_solo(t, (round * 3 + static_cast<int>(t)) % 7 == 0));
                REQUIRE(engine.set_track_mute(t, (round + static_cast<int>(t)) % 5 == 0));
                REQUIRE(engine.set_track_cue(t, (round + static_cast<int>(t)) % 11 == 0));
            }
            render(engine, out, 3, 4);
        }
        CHECK(log.total() == 0);
        CHECK(engine.dropped_events() == 0);
    } else {
        SUCCEED("guard compiled out in release builds");
    }
}
