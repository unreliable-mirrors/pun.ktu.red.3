// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "support/offline_render.hpp"
#include "support/realtime_stress.hpp"
#include "support/signal_analysis.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/engine.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <memory>
#include <stdexcept>
#include <thread>
#include <vector>

using pun::engine::Command;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::Event;
using pun::engine::EventType;
using pun::engine::ProjectSnapshot;
using pun::engine::TransportAction;
using pun::test::AudioBuffer;
using pun::test::BlockSizes;
using pun::test::OfflineRenderOptions;
using pun::test::Script;
using pun::test::ViolationLog;

namespace {

// A constant 1.0 sample with no attack or release: a note outputs exactly
// its velocity from its first frame and stops dead on note off. Rooted at
// 69, the key these tests play, so it plays as is (other keys would be
// pitch-shifted copies, issue #9).
void publish_dc(Engine& engine)
{
    pun::test::publish_sampler(engine, pun::test::dc_sample(1.0f, 48000), 69, pun::test::instant_envelope());
}

// A few seconds of notes, transport moves and tempo changes, several of them
// on the same sample and many off any power-of-two grid.
Script busy_script()
{
    Script s;
    s.push_back({0, Command::make_transport(TransportAction::start)});
    s.push_back({0, Command::make_note_on(69, 0.5f)});
    s.push_back({1001, Command::make_note_on(72, 0.8f)});
    s.push_back({1001, Command::make_set_tempo(97.5)});
    s.push_back({12345, Command::make_note_off(72)});
    s.push_back({12345, Command::make_note_on(60, 0.25f)});
    s.push_back({30000, Command::make_transport(TransportAction::stop)});
    s.push_back({30017, Command::make_note_on(81, 1.0f)});
    s.push_back({47999, Command::make_transport(TransportAction::start)});
    s.push_back({48000, Command::make_set_tempo(140.0)});
    s.push_back({60001, Command::make_note_off(81)});
    for (std::int64_t t = 70000; t < 140000; t += 3331) {
        s.push_back({t, Command::make_note_on(static_cast<std::uint8_t>(48 + (t % 37)), 0.6f)});
    }
    return s;
}

std::vector<Event> transport_events(const std::vector<Event>& events)
{
    std::vector<Event> out;
    for (const Event& e : events) {
        if (e.type == EventType::transport) {
            out.push_back(e);
        }
    }
    return out;
}

// One block, one channel: renders `frames` after pushing `commands`.
std::vector<float> render_block(Engine& engine, std::uint32_t frames, std::initializer_list<Command> commands = {})
{
    for (const Command& c : commands) {
        REQUIRE(engine.push_command(c));
    }
    std::vector<float> out(frames, -1.0f);
    float* channels[] = {out.data()};
    engine.render(channels, 1, frames);
    return out;
}

std::int64_t first_nonzero(const std::vector<float>& v)
{
    for (std::size_t i = 0; i < v.size(); ++i) {
        if (v[i] != 0.0f) {
            return static_cast<std::int64_t>(i);
        }
    }
    return -1;
}

} // namespace

TEST_CASE("engine renders 10 s of silence at 48 kHz / 128 as exactly 480000 zero frames", "[engine]")
{
    Engine engine;
    engine.prepare(48000.0, 128);
    OfflineRenderOptions options;
    options.channels = 2;
    options.blocks = BlockSizes::fixed(128);
    std::vector<std::uint32_t> blocks;
    options.block_log = &blocks;
    const AudioBuffer out = pun::test::render_seconds(engine, 10.0, options);

    REQUIRE(out.frames() == 480000);
    REQUIRE(out.channel_count() == 2);
    CHECK(pun::test::all_zero(out.channels[0]));
    CHECK(pun::test::all_zero(out.channels[1]));
    CHECK(blocks.size() == 3750);
    CHECK(engine.sample_time() == 480000);
}

TEST_CASE("engine output is bit-identical for fixed and varying block sizes", "[engine][determinism]")
{
    auto render = [](BlockSizes blocks, std::vector<Event>& events) {
        // No pitch cache thread: keys other than the root play live, the same
        // in every run (issue #9).
        Engine engine(pun::test::manual_pitch_cache());
        pun::test::publish_a440(engine);
        engine.prepare(48000.0, 512);
        OfflineRenderOptions options;
        options.channels = 2;
        options.blocks = std::move(blocks);
        options.script = busy_script();
        options.events = &events;
        AudioBuffer out = pun::test::render_offline(engine, 150000, options);
        CHECK(engine.dropped_events() == 0);
        return out;
    };

    std::vector<Event> fixed_events;
    std::vector<Event> random_events;
    std::vector<Event> cycled_events;
    std::vector<Event> one_events;
    const AudioBuffer fixed = render(BlockSizes::fixed(128), fixed_events);
    const AudioBuffer random = render(BlockSizes::random(1, 512, 1234), random_events);
    const AudioBuffer cycled = render(BlockSizes::cycle({1, 7, 512, 333, 64, 2}), cycled_events);
    const AudioBuffer single = render(BlockSizes::fixed(1), one_events);

    REQUIRE(fixed.frames() == 150000);
    CHECK(pun::test::rms(fixed.channels[0]) > 0.1); // something actually played
    CHECK(fixed == random);
    CHECK(fixed == cycled);
    CHECK(fixed == single);
    CHECK(fixed.channels[0] == fixed.channels[1]);

    // Transport changes happen at the same samples with the same values.
    const auto t_fixed = transport_events(fixed_events);
    const auto t_random = transport_events(random_events);
    REQUIRE(t_fixed.size() == 6); // started, tempo, stopped, armed, tempo, started on the bar line
    REQUIRE(t_random.size() == t_fixed.size());
    for (std::size_t i = 0; i < t_fixed.size(); ++i) {
        CHECK(t_fixed[i].sample_time == t_random[i].sample_time);
        CHECK(t_fixed[i].payload.transport.playing == t_random[i].payload.transport.playing);
        CHECK(t_fixed[i].payload.transport.tempo_bpm == t_random[i].payload.transport.tempo_bpm);
    }
    CHECK(t_fixed[1].sample_time == 1001);
    CHECK(t_fixed[1].payload.transport.tempo_bpm == 97.5);
    CHECK(t_fixed[3].payload.transport.armed);
    CHECK(t_fixed[5].payload.transport.playing);
}

TEST_CASE("a command at offset k takes effect exactly at sample k", "[engine][timing]")
{
    for (std::uint32_t k : {0u, 1u, 63u, 64u, 127u}) {
        Engine engine;
        publish_dc(engine);
        engine.set_master_limit_on(false); // timing / bit-exact MAIN: no limiter delay (issue #51)
        engine.prepare(48000.0, 128);
        const auto out = render_block(engine, 128, {Command::make_note_on(69, 0.75f, k)});
        INFO("k = " << k);
        CHECK(first_nonzero(out) == static_cast<std::int64_t>(k));
        CHECK(out[k] == 0.75f); // DC sample, no attack: exactly the velocity
    }

    SECTION("a note off at offset k silences from sample k")
    {
        Engine engine;
        publish_dc(engine);
        engine.set_master_limit_on(false); // timing / bit-exact MAIN: no limiter delay (issue #51)
        engine.prepare(48000.0, 128);
        const auto out =
            render_block(engine, 128, {Command::make_note_on(69, 0.5f, 10), Command::make_note_off(69, 100)});
        CHECK(pun::test::all_zero(std::span(out).subspan(0, 10)));
        CHECK(!pun::test::all_zero(std::span(out).subspan(10, 90)));
        CHECK(out[99] != 0.0f);
        CHECK(pun::test::all_zero(std::span(out).subspan(100)));
    }
}

TEST_CASE("offsets at or beyond the block length land at that sample in a later block", "[engine][timing]")
{
    SECTION("offset equal to the block length starts the next block")
    {
        Engine engine;
        publish_dc(engine);
        engine.set_master_limit_on(false); // timing / bit-exact MAIN: no limiter delay (issue #51)
        engine.prepare(48000.0, 128);
        const auto a = render_block(engine, 128, {Command::make_note_on(69, 0.5f, 128)});
        const auto b = render_block(engine, 128);
        CHECK(pun::test::all_zero(a));
        CHECK(first_nonzero(b) == 0);
        CHECK(b[0] == 0.5f);
    }

    SECTION("a far offset is held across blocks of varying size")
    {
        Engine engine;
        publish_dc(engine);
        engine.set_master_limit_on(false); // timing / bit-exact MAIN: no limiter delay (issue #51)
        engine.prepare(48000.0, 512);
        REQUIRE(engine.push_command(Command::make_note_on(69, 0.5f, 1000)));
        OfflineRenderOptions options;
        options.channels = 1;
        options.blocks = BlockSizes::random(1, 512, 99);
        const AudioBuffer out = pun::test::render_offline(engine, 4000, options);
        CHECK(first_nonzero(out.channels[0]) == 1000);
        CHECK(out.channels[0][1000] == 0.5f);
    }

    SECTION("the offset counts from the block the command is taken in")
    {
        Engine engine;
        publish_dc(engine);
        engine.set_master_limit_on(false); // timing / bit-exact MAIN: no limiter delay (issue #51)
        engine.prepare(48000.0, 128);
        (void)render_block(engine, 128);
        (void)render_block(engine, 128); // engine sample time is now 256
        const auto a = render_block(engine, 128, {Command::make_note_on(69, 0.5f, 300)}); // due at 556
        const auto b = render_block(engine, 128);
        const auto c = render_block(engine, 128);
        const auto d = render_block(engine, 128);
        CHECK(pun::test::all_zero(a));
        CHECK(pun::test::all_zero(b));
        CHECK(first_nonzero(c) == 556 - 512);
        CHECK(d[0] != 0.0f);
    }

    SECTION("a render call longer than max_block_size is split into blocks")
    {
        // Contract violation (asserted in debug), so only check it in release.
        if constexpr (!pun::engine::audio_thread_guard_enabled) {
            Engine engine;
            publish_dc(engine);
            engine.set_master_limit_on(false); // timing / bit-exact MAIN: no limiter delay (issue #51)
            engine.prepare(48000.0, 64);
            const auto out = render_block(engine, 256, {Command::make_note_on(69, 0.5f, 200)});
            CHECK(first_nonzero(out) == 200);
        }
    }
}

TEST_CASE("commands due at the same sample apply in queue order", "[engine][timing]")
{
    Engine engine;
    publish_dc(engine);
    engine.set_master_limit_on(false); // timing / bit-exact MAIN: no limiter delay (issue #51)
    engine.prepare(48000.0, 128);
    const auto on_then_off =
        render_block(engine, 128, {Command::make_note_on(69, 0.5f, 20), Command::make_note_off(69, 20)});
    CHECK(pun::test::all_zero(on_then_off));

    Engine other;
    publish_dc(other);
    other.set_master_limit_on(false); // timing / bit-exact MAIN: no limiter delay (issue #51)
    other.prepare(48000.0, 128);
    const auto off_then_on =
        render_block(other, 128, {Command::make_note_off(69, 20), Command::make_note_on(69, 0.5f, 20)});
    CHECK(first_nonzero(off_then_on) == 20);

    // A command with a later offset pushed first still applies later.
    Engine third;
    publish_dc(third);
    third.set_master_limit_on(false); // timing / bit-exact MAIN: no limiter delay (issue #51)
    third.prepare(48000.0, 128);
    const auto reordered =
        render_block(third, 128, {Command::make_note_on(69, 0.5f, 90), Command::make_note_on(69, 0.25f, 30)});
    CHECK(first_nonzero(reordered) == 30);
    CHECK(reordered[30] == 0.25f);
    CHECK(reordered[89] == 0.25f);
    CHECK(reordered[90] == 0.75f); // both voices
}

TEST_CASE("a full schedule defers commands without losing them", "[engine][timing]")
{
    EngineConfig config;
    config.schedule_capacity = 2;
    Engine engine(config);
    engine.prepare(48000.0, 128);
    for (double bpm : {100.0, 110.0, 120.0, 130.0}) {
        REQUIRE(engine.push_command(Command::make_set_tempo(bpm, 10)));
    }
    std::vector<Event> events;
    OfflineRenderOptions options;
    options.channels = 1;
    options.events = &events;
    (void)pun::test::render_offline(engine, 512, options);

    const auto changes = transport_events(events);
    REQUIRE(changes.size() == 4);
    CHECK(changes[0].sample_time == 10);
    CHECK(changes[1].sample_time == 10);
    CHECK(changes[2].sample_time == 138); // taken one block later: offset counts from there
    CHECK(changes[3].sample_time == 138);
    CHECK(changes[3].payload.transport.tempo_bpm == 130.0);
    CHECK(engine.schedule_overflows() == 1);
}

TEST_CASE("engine re-prepares with a new sample rate and block size", "[engine]")
{
    Engine engine;
    pun::test::publish_a440(engine);
    struct Setting {
        double rate;
        std::uint32_t block;
    };
    for (const Setting s : {Setting{48000.0, 128}, Setting{44100.0, 512}, Setting{96000.0, 64}, Setting{22050.0, 1}}) {
        INFO("rate " << s.rate << " block " << s.block);
        engine.prepare(s.rate, s.block);
        CHECK(engine.sample_rate() == s.rate);
        CHECK(engine.max_block_size() == s.block);
        CHECK(engine.sample_time() == 0);
        OfflineRenderOptions options;
        options.channels = 1;
        options.blocks = BlockSizes::fixed(s.block);
        options.script = {{0, Command::make_note_on(69, 0.5f)}};
        const AudioBuffer out = pun::test::render_seconds(engine, 0.5, options);
        CHECK(out.frames() == static_cast<std::size_t>(s.rate / 2));
        CHECK(pun::test::estimate_frequency(out.channels[0], s.rate) == Catch::Approx(440.0).epsilon(1e-3));
        CHECK(pun::test::peak(out.channels[0]) == Catch::Approx(0.5).epsilon(2e-3)); // linear interpolation
    }

    SECTION("re-prepare silences sources and drops scheduled commands")
    {
        engine.prepare(48000.0, 128);
        (void)render_block(engine, 128, {Command::make_note_on(69, 0.5f), Command::make_note_on(72, 0.5f, 5000)});
        engine.prepare(48000.0, 256);
        OfflineRenderOptions options;
        options.channels = 1;
        options.blocks = BlockSizes::fixed(256);
        CHECK(pun::test::all_zero(pun::test::render_offline(engine, 10000, options).channels[0]));
    }

    SECTION("invalid arguments are rejected")
    {
        CHECK_THROWS_AS(engine.prepare(0.0, 128), std::invalid_argument);
        CHECK_THROWS_AS(engine.prepare(48000.0, 0), std::invalid_argument);
    }
}

TEST_CASE("engine writes silence before prepare", "[engine]")
{
    Engine engine;
    std::vector<float> left(64, 1.0f);
    std::vector<float> right(64, 1.0f);
    float* channels[] = {left.data(), nullptr, right.data()};
    engine.render(channels, 3, 64);
    CHECK(pun::test::all_zero(left));
    CHECK(pun::test::all_zero(right));
    Event e{};
    CHECK_FALSE(engine.pop_event(e));
}

TEST_CASE("snapshots set the output gain from the next block", "[engine]")
{
    Engine engine;
    publish_dc(engine);
    engine.set_master_limit_on(false); // timing / bit-exact MAIN: no limiter delay (issue #51)
    engine.prepare(48000.0, 128);
    const auto before = render_block(engine, 128, {Command::make_note_on(69, 1.0f)});
    CHECK(before[0] == 1.0f);
    engine.publish(pun::test::sampler_snapshot(pun::test::dc_sample(1.0f, 48000), 69, pun::test::instant_envelope(),
                                               0.0, 0.5f));
    const auto after = render_block(engine, 128); // the note from the old snapshot keeps playing
    CHECK(after[0] == 0.5f);
}

TEST_CASE("two engine instances in one process render independently", "[engine][rt-guard]")
{
    auto script_for = [](std::uint8_t note, std::int64_t at) {
        return Script{{at, Command::make_note_on(note, 0.5f)}, {at + 20000, Command::make_note_off(note)}};
    };
    // No pitch cache thread: 76 plays live in every run (issue #9).
    auto solo = [](const Script& script, double rate) {
        Engine engine(pun::test::manual_pitch_cache());
        pun::test::publish_a440(engine);
        engine.prepare(rate, 256);
        OfflineRenderOptions options;
        options.channels = 1;
        options.script = script;
        return pun::test::render_offline(engine, 48000, options);
    };
    const Script script_a = script_for(69, 100);
    const Script script_b = script_for(76, 7000);
    const AudioBuffer ref_a = solo(script_a, 48000.0);
    const AudioBuffer ref_b = solo(script_b, 44100.0);
    REQUIRE(ref_a != ref_b);

    SECTION("interleaved on one thread")
    {
        Engine a(pun::test::manual_pitch_cache());
        Engine b(pun::test::manual_pitch_cache());
        pun::test::publish_a440(a);
        pun::test::publish_a440(b);
        a.prepare(48000.0, 256);
        b.prepare(44100.0, 256);
        AudioBuffer out_a(48000.0, 1, 48000);
        AudioBuffer out_b(44100.0, 1, 48000);
        std::size_t next_a = 0;
        std::size_t next_b = 0;
        for (std::int64_t t = 0; t < 48000; t += 128) {
            auto feed = [t](Engine& e, const Script& s, std::size_t& next) {
                while (next < s.size() && s[next].time < t + 128) {
                    REQUIRE(e.push_command(Command{s[next].command.type,
                                                   static_cast<std::uint32_t>(s[next].time - t),
                                                   s[next].command.payload}));
                    ++next;
                }
            };
            feed(a, script_a, next_a);
            feed(b, script_b, next_b);
            float* pa[] = {out_a.channels[0].data() + t};
            float* pb[] = {out_b.channels[0].data() + t};
            a.render(pa, 1, 128);
            b.render(pb, 1, 128);
        }
        CHECK(out_a.channels == ref_a.channels);
        CHECK(out_b.channels == ref_b.channels);
    }

    SECTION("concurrently on two threads, each with its own guard")
    {
        ViolationLog log_a;
        ViolationLog log_b;
        AudioBuffer out_a;
        AudioBuffer out_b;
        auto run = [](const Script& script, double rate, ViolationLog& log, AudioBuffer& out) {
            EngineConfig config = pun::test::manual_pitch_cache();
            config.violation_handler = &ViolationLog::record;
            config.violation_context = &log;
            Engine engine(config);
            pun::test::publish_a440(engine);
            engine.prepare(rate, 256);
            OfflineRenderOptions options;
            options.channels = 1;
            options.blocks = BlockSizes::random(1, 256, static_cast<std::uint32_t>(rate));
            options.script = script;
            out = pun::test::render_offline(engine, 48000, options);
        };
        std::thread ta([&] { run(script_a, 48000.0, log_a, out_a); });
        std::thread tb([&] { run(script_b, 44100.0, log_b, out_b); });
        ta.join();
        tb.join();
        CHECK(out_a.channels == ref_a.channels);
        CHECK(out_b.channels == ref_b.channels);
        CHECK(log_a.total() == 0);
        CHECK(log_b.total() == 0);
    }
}

TEST_CASE("render runs under the audio-thread guard without violations", "[engine][realtime][rt-guard]")
{
    ViolationLog log;
    {
        EngineConfig config;
        config.violation_handler = &ViolationLog::record;
        config.violation_context = &log;
        config.housekeeping_period = std::chrono::milliseconds{1};
        config.snapshot_retire_capacity = 4; // also exercise the deferred-swap path
        config.voices = 16; // steal often
        Engine engine(config);
        engine.prepare(48000.0, 256);
        const auto shared = pun::test::a440_sample();

        BlockSizes blocks = BlockSizes::random(1, 256, 7);
        std::vector<float> left(256);
        std::vector<float> right(256);
        float* channels[] = {left.data(), right.data()};
        Event e{};
        for (int i = 0; i < 4000; ++i) {
            const auto note = static_cast<std::uint8_t>(40 + i % 40);
            (void)engine.push_command(Command::make_note_on(note, 0.5f, static_cast<std::uint32_t>(i % 300)));
            (void)engine.push_command(Command::make_note_off(note, static_cast<std::uint32_t>(i % 500)));
            if (i % 50 == 0) {
                (void)engine.push_command(Command::make_set_tempo(60.0 + i % 120));
                (void)engine.push_command(Command::make_transport(i % 100 == 0 ? TransportAction::start
                                                                                : TransportAction::stop));
            }
            if (i % 3 == 0) {
                // Alternate between a shared sample and a fresh one, so some
                // snapshots are held for their voices and some samples die
                // with their snapshot.
                auto snapshot = pun::test::sampler_snapshot(
                    i % 2 == 0 ? shared : pun::test::dc_sample(0.25f, 2000), 60, {}, 0.0,
                    static_cast<float>(i % 10) / 10.0f);
                engine.publish(std::move(snapshot));
            }
            engine.render(channels, 2, blocks.next());
            while (engine.pop_event(e)) {
            }
        }
    }
    CHECK(log.total() == 0);
}
