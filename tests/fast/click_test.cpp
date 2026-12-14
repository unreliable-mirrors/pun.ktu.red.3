// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// CLICK / metronome (issue #78, ADR 0066, 0070): a click on every grid beat
// while the transport plays, the accent on the bar line, sample-accurate;
// on/off, level, the route (CUE by default, MAIN without a cue pair); the
// count-in (0 / 1 / 2 bars after the next bar line); never in export.
//
// The engines here have no sound but the click. 48 kHz, 120 BPM: a beat
// is 24000 frames, a bar 96000; the grid's bar lines are at 0, 96000, ...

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
#include <utility>
#include <vector>

using pun::engine::Command;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::Event;
using pun::engine::EventType;
using pun::engine::TransportAction;
using ClickRoute = pun::engine::Engine::ClickRoute;

namespace {

constexpr double rate = 48000.0;
constexpr std::uint32_t max_block = 1024;
constexpr std::int64_t beat = 24000;
constexpr std::int64_t bar = 4 * beat;

EngineConfig manual_config()
{
    EngineConfig config = pun::test::manual_pitch_cache({}, 12);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    return config;
}

std::unique_ptr<Engine> make_engine(bool limit = false)
{
    auto engine = std::make_unique<Engine>(manual_config());
    engine->set_master_limit_on(limit);
    engine->prepare(rate, max_block);
    return engine;
}

struct Out {
    std::vector<float> ch[4];
    std::vector<Event> events;
};

// Renders `frames` more frames into `channels` outputs (2 or 4) in blocks
// of `block` (cycling through a few sizes when 0).
void render(Engine& engine, Out& out, std::int64_t frames, std::uint32_t channels = 2, std::uint32_t block = 128)
{
    static constexpr std::uint32_t odd[] = {77, 1000, 1, 513, 256, 999};
    std::size_t k = 0;
    while (frames > 0) {
        const std::uint32_t want = block != 0 ? block : odd[k++ % std::size(odd)];
        const auto n = static_cast<std::uint32_t>(std::min<std::int64_t>(want, frames));
        float* outputs[4]{};
        const std::size_t at = out.ch[0].size();
        for (std::uint32_t c = 0; c < 4; ++c) {
            out.ch[c].resize(at + n, 0.0f);
            outputs[c] = out.ch[c].data() + at;
        }
        engine.render(nullptr, 0, outputs, channels, n);
        Event e{};
        while (engine.pop_event(e)) {
            out.events.push_back(e);
        }
        frames -= n;
    }
}

// The expected click: one at each of `at` (accent on the bar lines,
// frames multiple of `bar`), x gain, shifted by `latency`.
std::vector<float> expected(const Engine& engine, std::size_t length, const std::vector<std::int64_t>& at,
                            float gain = 1.0f, std::int64_t latency = 0)
{
    std::vector<float> x(length, 0.0f);
    for (const std::int64_t a : at) {
        const auto sound = engine.click_sound(a % bar == 0);
        for (std::size_t k = 0; k < sound.size(); ++k) {
            const auto i = static_cast<std::size_t>(a + latency) + k;
            if (i < length) {
                x[i] = sound[k] * gain;
            }
        }
    }
    return x;
}

// Largest difference.
float diff(const std::vector<float>& a, const std::vector<float>& b)
{
    float d = 0.0f;
    for (std::size_t i = 0; i < a.size() && i < b.size(); ++i) {
        d = std::max(d, std::abs(a[i] - b[i]));
    }
    return d;
}

std::vector<std::int64_t> beats_from(std::int64_t first, std::int64_t until)
{
    std::vector<std::int64_t> v;
    for (std::int64_t f = first; f < until; f += beat) {
        v.push_back(f);
    }
    return v;
}

std::vector<Event> transports(const Out& out)
{
    std::vector<Event> v;
    for (const Event& e : out.events) {
        if (e.type == EventType::transport) {
            v.push_back(e);
        }
    }
    return v;
}

} // namespace

TEST_CASE("click: defaults, ranges and refusals", "[click]")
{
    auto engine = make_engine();
    CHECK_FALSE(engine->click_on());
    CHECK(engine->click_level_db() == -6.0f);
    CHECK(engine->click_route() == ClickRoute::cue);
    CHECK(engine->count_in_bars() == 0);
    CHECK_FALSE(engine->export_render());
    CHECK_FALSE(engine->set_click_level_db(std::numeric_limits<float>::quiet_NaN()));
    CHECK(engine->set_click_level_db(3.0f));
    CHECK(engine->click_level_db() == 0.0f);
    CHECK(engine->set_click_level_db(-std::numeric_limits<float>::infinity()));
    CHECK(engine->click_level_db() == -std::numeric_limits<float>::infinity());
    CHECK(engine->set_count_in_bars(2));
    CHECK_FALSE(engine->set_count_in_bars(3));
    CHECK(engine->count_in_bars() == 2);
    // The sounds: 30 ms, the accent higher and louder, the peak on the first frame.
    const auto b = engine->click_sound(false);
    const auto a = engine->click_sound(true);
    REQUIRE(b.size() == 1440);
    REQUIRE(a.size() == 1440);
    CHECK(a[0] == Catch::Approx(1.0f));
    CHECK(b[0] == Catch::Approx(0.5f));
    CHECK(std::abs(a.back()) < 1e-3f);
    // Off by default: playing makes no sound.
    REQUIRE(engine->push_command(Command::make_transport(TransportAction::start)));
    Out out;
    render(*engine, out, bar);
    CHECK(diff(out.ch[0], std::vector<float>(out.ch[0].size(), 0.0f)) == 0.0f);
}

TEST_CASE("click: on each beat's frame while the transport plays, the accent on the bar line, at any block size",
          "[click][engine]")
{
    const std::int64_t length = 3 * bar + beat / 2;
    // PLAY mid beat 1: armed, starts on the bar line at 96000; no click before.
    const auto run = [&](std::uint32_t block) {
        auto engine = make_engine();
        engine->set_click_on(true);
        REQUIRE(engine->set_click_level_db(0.0f));
        engine->set_click_route(ClickRoute::main);
        REQUIRE(engine->push_command(Command::make_transport(TransportAction::start, 30000)));
        Out out;
        render(*engine, out, length, 2, block);
        return std::make_pair(std::move(engine), std::move(out));
    };
    auto [engine, out] = run(128);
    const auto want = expected(*engine, out.ch[0].size(), beats_from(bar, length));
    CHECK(diff(out.ch[0], want) < 1e-6f);
    CHECK(diff(out.ch[1], want) < 1e-6f);
    // Exactly at the beat events' frames, the accent on beat 0.
    std::size_t beats = 0;
    for (const Event& e : out.events) {
        if (e.type == EventType::beat && e.sample_time >= bar && e.sample_time < length) {
            const float peak = e.payload.beat.beat == 0 ? 1.0f : 0.5f;
            CHECK(out.ch[0][static_cast<std::size_t>(e.sample_time)] == Catch::Approx(peak).margin(1e-6));
            CHECK(out.ch[0][static_cast<std::size_t>(e.sample_time) - 1] == 0.0f);
            ++beats;
        }
    }
    CHECK(beats == 9);
    // The same frames for odd block sizes.
    auto [engine2, out2] = run(0);
    CHECK(diff(out.ch[0], out2.ch[0]) == 0.0f);
    // STOP: no more clicks.
    REQUIRE(engine->push_command(Command::make_transport(TransportAction::stop)));
    Out after;
    render(*engine, after, bar);
    CHECK(diff(after.ch[0], std::vector<float>(after.ch[0].size(), 0.0f)) < 1e-6f);
}

TEST_CASE("click: the level; with LIMIT on it comes out with MAIN's latency", "[click][engine]")
{
    auto engine = make_engine(true);
    const auto latency = static_cast<std::int64_t>(engine->output_latency());
    REQUIRE(latency > 0);
    engine->set_click_on(true);
    REQUIRE(engine->set_click_level_db(-6.0f));
    engine->set_click_route(ClickRoute::main);
    REQUIRE(engine->push_command(Command::make_transport(TransportAction::start)));
    Out out;
    const std::int64_t length = 2 * bar;
    render(*engine, out, length);
    const auto want = expected(*engine, out.ch[0].size(), beats_from(0, length), pun::engine::level_gain(-6.0f), latency);
    CHECK(diff(out.ch[0], want) < 1e-5f);
    CHECK_FALSE(engine->master_clip());
}

TEST_CASE("click: the route, with a 4-output render: CUE by default, MAIN without the pair", "[click][cue][engine]")
{
    const std::int64_t length = bar + beat;
    SECTION("CUE: on the cue pair alone, lined up with MAIN, through CUE MIX and level")
    {
        auto engine = make_engine(true);
        engine->set_cue_output(2);
        engine->set_click_on(true);
        REQUIRE(engine->set_click_level_db(0.0f));
        REQUIRE(engine->push_command(Command::make_transport(TransportAction::start)));
        Out out;
        render(*engine, out, length, 4);
        CHECK(engine->click_on_cue());
        const auto latency = static_cast<std::int64_t>(engine->output_latency());
        const auto want = expected(*engine, out.ch[0].size(), beats_from(0, length), 0.7f, latency); // CUE MIX 30/70
        CHECK(diff(out.ch[2], want) < 1e-5f);
        CHECK(diff(out.ch[3], want) < 1e-5f);
        const std::vector<float> silence(out.ch[0].size(), 0.0f);
        CHECK(diff(out.ch[0], silence) == 0.0f);
        CHECK(diff(out.ch[1], silence) == 0.0f);
    }
    SECTION("CUE with 2 outputs: MAIN")
    {
        auto engine = make_engine();
        engine->set_cue_output(2);
        engine->set_click_on(true);
        REQUIRE(engine->set_click_level_db(0.0f));
        REQUIRE(engine->push_command(Command::make_transport(TransportAction::start)));
        Out out;
        render(*engine, out, length, 2);
        CHECK_FALSE(engine->click_on_cue());
        CHECK(diff(out.ch[0], expected(*engine, out.ch[0].size(), beats_from(0, length))) < 1e-6f);
    }
    SECTION("MAIN with the pair: on MAIN, and in CUE only through CUE MIX")
    {
        auto engine = make_engine();
        engine->set_cue_output(2);
        engine->set_click_on(true);
        REQUIRE(engine->set_click_level_db(0.0f));
        engine->set_click_route(ClickRoute::main);
        REQUIRE(engine->push_command(Command::make_transport(TransportAction::start)));
        Out out;
        render(*engine, out, length, 4);
        CHECK_FALSE(engine->click_on_cue());
        const auto want = expected(*engine, out.ch[0].size(), beats_from(0, length));
        CHECK(diff(out.ch[0], want) < 1e-6f);
        REQUIRE(engine->set_cue_mix(0.0f));
        Out cue_only;
        render(*engine, cue_only, length, 4);
        const std::vector<float> settled(cue_only.ch[2].begin() + 128, cue_only.ch[2].end()); // the mix ramps over a block
        CHECK(diff(settled, std::vector<float>(settled.size(), 0.0f)) < 1e-6f);
    }
}

TEST_CASE("click: the count-in counts from the next bar line and the transport starts N bars later", "[click][engine]")
{
    for (const std::uint32_t bars : {1u, 2u}) {
        for (const bool click : {false, true}) {
            CAPTURE(bars, click);
            auto engine = make_engine();
            engine->set_click_on(click);
            REQUIRE(engine->set_click_level_db(0.0f));
            engine->set_click_route(ClickRoute::main);
            REQUIRE(engine->set_count_in_bars(bars));
            REQUIRE(engine->push_command(Command::make_transport(TransportAction::start, 30000)));
            Out out;
            render(*engine, out, 30000 + 256);
            CHECK(engine->transport_mode() == Engine::transport_armed);
            CHECK(engine->count_in_beats_left() == 4 * bars);
            render(*engine, out, bar + 2 * beat + 12000 - static_cast<std::int64_t>(out.ch[0].size())); // in its 3rd beat
            CHECK(engine->transport_mode() == Engine::transport_armed);
            CHECK(engine->count_in_beats_left() == 4 * bars - 3);
            const std::int64_t start = bar + static_cast<std::int64_t>(bars) * bar;
            const std::int64_t length = start + bar + beat / 2;
            render(*engine, out, length - static_cast<std::int64_t>(out.ch[0].size()));
            CHECK(engine->transport_mode() == Engine::transport_playing);
            CHECK(engine->count_in_beats_left() == 0);
            // Armed at PLAY, playing at the bar line N bars after the next one.
            const auto t = transports(out);
            REQUIRE(t.size() == 2);
            CHECK(t[0].sample_time == 30000);
            CHECK(t[0].payload.transport.armed);
            CHECK_FALSE(t[0].payload.transport.playing);
            CHECK(t[1].sample_time == start);
            CHECK(t[1].payload.transport.playing);
            // The count-in clicks even with CLICK off; the transport's only with it on.
            auto at = beats_from(bar, start);
            if (click) {
                for (const std::int64_t f : beats_from(start, length)) {
                    at.push_back(f);
                }
            }
            CHECK(diff(out.ch[0], expected(*engine, out.ch[0].size(), at)) < 1e-6f);
        }
    }
}

TEST_CASE("click: STOP ends a count-in; PLAY on a bar line counts from it; REC's start has none", "[click][engine]")
{
    SECTION("STOP")
    {
        auto engine = make_engine();
        REQUIRE(engine->set_count_in_bars(1));
        REQUIRE(engine->push_command(Command::make_transport(TransportAction::start, 100)));
        Out out;
        render(*engine, out, bar + beat + 5000);
        REQUIRE(engine->push_command(Command::make_transport(TransportAction::stop)));
        render(*engine, out, 2 * bar);
        CHECK(engine->transport_mode() == Engine::transport_stopped);
        const auto t = transports(out);
        REQUIRE(t.size() == 2);
        CHECK_FALSE(t[1].payload.transport.armed);
        CHECK_FALSE(t[1].payload.transport.playing);
        CHECK(diff(out.ch[0], expected(*engine, out.ch[0].size(), {bar, bar + beat}, pun::engine::level_gain(-6.0f))) < 1e-6f);
    }
    SECTION("PLAY at a bar line's frame")
    {
        auto engine = make_engine();
        REQUIRE(engine->set_count_in_bars(1));
        REQUIRE(engine->push_command(Command::make_transport(TransportAction::start, 0)));
        Out out;
        render(*engine, out, bar + beat);
        const auto t = transports(out);
        REQUIRE(t.size() == 2);
        CHECK(t[1].sample_time == bar);
        CHECK(diff(out.ch[0], expected(*engine, out.ch[0].size(), beats_from(0, bar), pun::engine::level_gain(-6.0f))) < 1e-6f);
    }
    SECTION("a start without count-in ends one in progress: the next bar line")
    {
        auto engine = make_engine();
        REQUIRE(engine->set_count_in_bars(2));
        REQUIRE(engine->push_command(Command::make_transport(TransportAction::start, 100)));
        Out out;
        render(*engine, out, bar + 5000);
        REQUIRE(engine->push_command(Command::make_transport(TransportAction::start, 0, false)));
        render(*engine, out, bar);
        const auto t = transports(out);
        REQUIRE(t.size() >= 2);
        CHECK(t.back().sample_time == 2 * bar);
        CHECK(t.back().payload.transport.playing);
    }
}

TEST_CASE("click: export renders have no click and no count-in", "[click][engine]")
{
    auto engine = make_engine();
    engine->set_click_on(true);
    REQUIRE(engine->set_click_level_db(0.0f));
    engine->set_click_route(ClickRoute::main);
    REQUIRE(engine->set_count_in_bars(2));
    engine->set_export(true);
    REQUIRE(engine->push_command(Command::make_transport(TransportAction::start, 30000)));
    Out out;
    render(*engine, out, 3 * bar);
    const auto t = transports(out);
    REQUIRE(t.size() == 2);
    CHECK(t[1].sample_time == bar); // no count-in: the next bar line
    CHECK(diff(out.ch[0], std::vector<float>(out.ch[0].size(), 0.0f)) == 0.0f);
    // Export off again: it clicks.
    engine->set_export(false);
    Out more;
    render(*engine, more, bar);
    CHECK(diff(more.ch[0], std::vector<float>(more.ch[0].size(), 0.0f)) > 0.5f);
}

TEST_CASE("click: in the bars asked for while stopped, for HUM's SING; the transport isn't started", "[click][engine]")
{
    auto engine = make_engine();
    engine->set_click_bars(1, 3);
    Out out;
    render(*engine, out, 4 * bar, 2, 0);
    std::vector<std::int64_t> at;
    for (std::int64_t b = 4; b < 12; ++b) {
        at.push_back(b * beat);
    }
    const float gain = std::pow(10.0f, -6.0f / 20.0f);
    CHECK(diff(out.ch[0], expected(*engine, out.ch[0].size(), at, gain)) < 1e-5f);
    CHECK(engine->transport_mode() == Engine::transport_stopped);
    // Playing, CLICK decides alone.
    engine->set_click_bars(0, 1000);
    REQUIRE(engine->push_command(Command::make_transport(TransportAction::start)));
    Out more;
    render(*engine, more, bar);
    CHECK(diff(more.ch[0], std::vector<float>(more.ch[0].size(), 0.0f)) == 0.0f);
    engine->set_click_bars(3, 3);
    REQUIRE(engine->push_command(Command::make_transport(TransportAction::stop)));
    Out none;
    render(*engine, none, bar);
    CHECK(diff(none.ch[0], std::vector<float>(none.ch[0].size(), 0.0f)) == 0.0f);
}

TEST_CASE("click: no allocation or lock on the audio thread while its settings move",
          "[click][engine][realtime][rt-guard]")
{
    if constexpr (pun::engine::audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        EngineConfig config = manual_config();
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        engine.set_cue_output(2);
        engine.prepare(rate, 512);
        Out out;
        for (int round = 0; round < 24; ++round) {
            engine.set_click_on(round % 3 != 0);
            REQUIRE(engine.set_click_level_db(-static_cast<float>(round % 13)));
            engine.set_click_route(round % 2 == 0 ? ClickRoute::cue : ClickRoute::main);
            REQUIRE(engine.set_count_in_bars(static_cast<std::uint32_t>(round % 3)));
            engine.set_export(round % 7 == 6);
            engine.set_click_bars(0, round % 2 == 0 ? 1000u : 0u); // issue #357
            REQUIRE(engine.push_command(
                Command::make_transport(round % 4 == 3 ? TransportAction::stop : TransportAction::start)));
            render(engine, out, beat + 333, round % 5 == 0 ? 2 : 4, 512);
            out = Out{};
        }
        CHECK(log.total() == 0);
    }
}
