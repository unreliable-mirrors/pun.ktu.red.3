// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// HEAR (issue #327, ADR 0362): an extra player that loops a clip with a
// track's sound. At once while the transport is stopped, from the next bar
// line while it runs; looped on its own clock; on CUE only when CUE is live,
// else on MAIN; one at a time; stopped by stop_hear, STOP ALL, PANIC, its
// clip removed and its track's sound cleared; its notes are not the
// track's (no events, not recorded), and the track plays on unchanged.

#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/clip.hpp>
#include <pun/engine/engine.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

using Catch::Approx;
using pun::engine::ClipContents;
using pun::engine::ClipId;
using pun::engine::ClipNote;
using pun::engine::ClipTick;
using pun::engine::Command;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::Event;
using pun::engine::EventType;
using pun::engine::HearState;
using pun::engine::HearStatus;
using pun::engine::LaunchQuantize;
using pun::engine::ProjectSnapshot;
using pun::engine::TransportAction;

namespace {

constexpr double rate = 48000.0;
constexpr std::uint32_t block = 128;
constexpr std::size_t beat = 24000; // frames at 120 BPM
constexpr std::size_t bar = 4 * beat;
constexpr std::size_t tick = beat / pun::engine::ticks_per_beat; // 25 frames

EngineConfig manual_config()
{
    EngineConfig config = pun::test::manual_pitch_cache({}, 0);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    return config;
}

// A DC sound rooted at 60 with no attack or release: non-zero exactly while
// a note of 60 sounds.
std::unique_ptr<ProjectSnapshot> dc_instrument(float value)
{
    return pun::test::sampler_snapshot(pun::test::dc_sample(value, 960000), 60, pun::test::instant_envelope());
}

ClipNote note(ClipTick start, ClipTick length)
{
    ClipNote n;
    n.pitch = 60;
    n.start = start;
    n.length = length;
    n.velocity = 127;
    return n;
}

// A 1-bar clip of one note of 60.
ClipContents one_note(ClipTick start, ClipTick length)
{
    ClipContents c;
    c.beats = 4;
    c.notes.push_back(note(start, length));
    return c;
}

struct Out {
    std::vector<float> ch[4];
    std::vector<Event> events;
    [[nodiscard]] std::size_t frames() const { return ch[0].size(); }
};

// Renders up to `to` frames in all (whole blocks; the last one shorter).
void render_to(Engine& engine, Out& out, std::size_t to, std::uint32_t channels = 2)
{
    while (out.frames() < to) {
        const auto n = static_cast<std::uint32_t>(std::min<std::size_t>(block, to - out.frames()));
        float* outputs[4]{};
        const std::size_t at = out.frames();
        for (std::uint32_t c = 0; c < 4; ++c) {
            out.ch[c].resize(at + n, 0.0f);
            outputs[c] = out.ch[c].data() + at;
        }
        engine.render(nullptr, 0, outputs, channels, n);
        Event e{};
        while (engine.pop_event(e)) {
            out.events.push_back(e);
        }
    }
}

std::unique_ptr<Engine> prepared(bool cue = false)
{
    auto engine = std::make_unique<Engine>(manual_config());
    if (cue) {
        engine->set_cue_output(2);
        REQUIRE(engine->set_cue_mix(0.0f)); // CUE alone: the cued tracks and HEAR
    }
    engine->prepare(rate, block);
    engine->publish(0, dc_instrument(0.25f));
    return engine;
}

// Frames of channel c in [from, to) that are (non-)zero.
std::size_t nonzero(const Out& out, std::uint32_t c, std::size_t from, std::size_t to)
{
    std::size_t n = 0;
    for (std::size_t i = from; i < to && i < out.frames(); ++i) {
        n += out.ch[c][i] != 0.0f ? 1u : 0u;
    }
    return n;
}

std::size_t count(const Out& out, EventType type)
{
    std::size_t n = 0;
    for (const Event& e : out.events) {
        n += e.type == type ? 1u : 0u;
    }
    return n;
}

} // namespace

TEST_CASE("hear: stopped, it starts at once and loops the clip on its own clock, on MAIN without CUE",
          "[hear][engine]")
{
    const auto engine = prepared();
    const ClipId id = engine->clip_store().create(one_note(0, 480)); // half a beat at the bar's start
    Out out;
    render_to(*engine, out, 235 * block); // mid-bar: no bar line here
    CHECK(engine->hear_status().state == HearState::off);
    REQUIRE(engine->start_hear(0, id));
    const std::size_t f = out.frames(); // the next block's first frame
    render_to(*engine, out, f + 2 * bar + beat);
    const std::size_t l = engine->output_latency();

    // Each loop: the note's 12000 frames, then silence to the bar's end.
    CHECK(nonzero(out, 0, 0, f + l) == 0);
    for (std::size_t loop = 0; loop < 3; ++loop) {
        const std::size_t at = f + l + loop * bar;
        INFO("loop " << loop);
        CHECK(nonzero(out, 0, at, at + 480 * tick) == 480 * tick);
        CHECK(nonzero(out, 1, at, at + 480 * tick) == 480 * tick);
        if (loop < 2) {
            CHECK(nonzero(out, 0, at + 480 * tick, at + bar) == 0);
        }
    }
    const HearStatus s = engine->hear_status();
    CHECK(s.state == HearState::playing);
    CHECK(s.clip == id);
    CHECK(s.track == 0);
    CHECK_FALSE(s.on_cue);

    // Not the track's notes: its voices, clip events, voice count and
    // recorded notes see nothing.
    CHECK(engine->voices().active_voices() == 0);
    CHECK(count(out, EventType::clip_note) == 0);
    CHECK(count(out, EventType::clip_step) == 0);
    CHECK(count(out, EventType::voice_count) == 0);
    CHECK(count(out, EventType::key_not_cached) == 0);
    CHECK(engine->notes_played(0, -1.0e9, 1.0e9).empty());
}

TEST_CASE("hear: while the transport runs it starts on the next bar line, on CUE only; MAIN and the track "
          "are unchanged",
          "[hear][engine][cue]")
{
    // The track plays its own clip (a note on every beat) through MAIN in
    // both runs; one run also HEARs another clip with the track's sound.
    ClipContents own;
    own.beats = 4;
    for (ClipTick b = 0; b < 4; ++b) {
        own.notes.push_back(note(b * pun::engine::ticks_per_beat, 240));
    }
    const auto run = [&](bool hear, Out& out) {
        const auto engine = prepared(true);
        const ClipId mine = engine->clip_store().create(own);
        const ClipId heard = engine->clip_store().create(one_note(960, 480)); // on beat 2
        REQUIRE(engine->push_command(Command::make_transport(TransportAction::start)));
        REQUIRE(engine->play_clip(0, mine));
        render_to(*engine, out, 30000, 4); // into beat 2 of bar 1
        if (hear) {
            REQUIRE(engine->start_hear(0, heard));
            render_to(*engine, out, 30000 + 2 * block, 4);
            const HearStatus s = engine->hear_status();
            CHECK(s.state == HearState::waiting);
            CHECK(s.on_cue);
        }
        render_to(*engine, out, 3 * bar, 4);
        if (hear) {
            const HearStatus s = engine->hear_status();
            CHECK(s.state == HearState::playing);
            CHECK(s.on_cue);
            CHECK(engine->voices().active_voices() <= 1); // the track's own: one note at a time
        }
        return engine->output_latency();
    };
    Out with;
    Out without;
    const std::size_t l = run(true, with);
    (void)run(false, without);
    REQUIRE(with.frames() == without.frames());

    // MAIN: the same samples, HEAR or not.
    CHECK(with.ch[0] == without.ch[0]);
    CHECK(with.ch[1] == without.ch[1]);
    CHECK(nonzero(with, 0, 0, with.frames()) > 0);
    // CUE: silent without HEAR; with it, HEAR's note from the bar line's
    // beat 2 on (lined up with MAIN), and each loop after.
    CHECK(nonzero(without, 2, 0, without.frames()) == 0);
    const std::size_t at = bar + beat + l; // HEAR's tick 0 is the bar line at 96000
    CHECK(nonzero(with, 2, 0, at) == 0);
    CHECK(nonzero(with, 2, at, at + 480 * tick) == 480 * tick);
    CHECK(nonzero(with, 3, at, at + 480 * tick) == 480 * tick);
    CHECK(nonzero(with, 2, at + 480 * tick, at + bar) == 0);
    CHECK(nonzero(with, 2, at + bar, at + bar + 480 * tick) == 480 * tick);
    // Its notes were not the track's clip notes.
    CHECK(count(with, EventType::clip_note) == count(without, EventType::clip_note));
}

TEST_CASE("hear: at the track's Level, through the track's sound only", "[hear][engine]")
{
    const auto level_at = [](float db) {
        const auto engine = prepared();
        engine->set_master_comp_on(false);
        engine->set_master_limit_on(false);
        REQUIRE(engine->set_track_level(0, db));
        const ClipId id = engine->clip_store().create(one_note(0, 3840));
        REQUIRE(engine->start_hear(0, id));
        Out out;
        render_to(*engine, out, 20000);
        return out.ch[0][15000];
    };
    const float unity = level_at(0.0f);
    CHECK(unity != 0.0f);
    CHECK(level_at(-6.0206f) == Approx(0.5f * unity).epsilon(1e-3));
}

TEST_CASE("hear: one at a time, a second start replaces the first", "[hear][engine]")
{
    const auto engine = prepared();
    engine->publish(1, dc_instrument(-0.125f));
    engine->set_master_limit_on(false);
    const ClipId id = engine->clip_store().create(one_note(0, 3840)); // the whole bar
    REQUIRE(engine->start_hear(0, id));
    Out out;
    render_to(*engine, out, 10000);
    CHECK(out.ch[0][9000] > 0.0f);
    CHECK(engine->hear_status().track == 0);
    REQUIRE(engine->start_hear(1, id)); // stopped: at once, and the first goes
    const std::size_t f = out.frames();
    render_to(*engine, out, f + 10000);
    const HearStatus s = engine->hear_status();
    CHECK(s.state == HearState::playing);
    CHECK(s.track == 1);
    CHECK(s.clip == id);
    // Past the first one's release (capped at PANIC's), only track 1's
    // sound: both together would be positive.
    std::size_t wrong = 0;
    for (std::size_t i = f + 2400; i < out.frames(); ++i) {
        wrong += out.ch[0][i] < 0.0f ? 0u : 1u;
    }
    CHECK(wrong == 0);
}

TEST_CASE("hear: stop_hear, STOP ALL, PANIC, its clip removed and its track cleared stop it", "[hear][engine]")
{
    for (int way = 0; way < 5; ++way) {
        INFO("way " << way);
        const auto engine = prepared();
        engine->set_master_limit_on(false);
        const ClipId id = engine->clip_store().create(one_note(0, 3840));
        REQUIRE(engine->start_hear(0, id));
        Out out;
        render_to(*engine, out, 10000);
        REQUIRE(nonzero(out, 0, 5000, 10000) == 5000);
        switch (way) {
        case 0:
            REQUIRE(engine->stop_hear());
            break;
        case 1:
            REQUIRE(engine->stop_all(LaunchQuantize::bar));
            break;
        case 2:
            REQUIRE(engine->panic());
            break;
        case 3:
            REQUIRE(engine->clip_store().remove(id));
            break;
        default:
            REQUIRE(engine->clear_track_sound(0));
            break;
        }
        render_to(*engine, out, 30000);
        CHECK(nonzero(out, 0, 20000, 30000) == 0);
        const HearStatus s = engine->hear_status();
        CHECK(s.state == HearState::off);
        CHECK(s.clip == pun::engine::no_clip);
    }
}

TEST_CASE("hear: start_hear refuses a track or clip that does not exist", "[hear][engine]")
{
    const auto engine = prepared();
    const ClipId id = engine->clip_store().create(one_note(0, 480));
    CHECK_FALSE(engine->start_hear(engine->track_count(), id));
    CHECK_FALSE(engine->start_hear(0, pun::engine::no_clip));
    CHECK_FALSE(engine->start_hear(0, id + 100));
    CHECK(engine->start_hear(0, id));
}

TEST_CASE("hear: start, replace, stop, STOP ALL, PANIC, export, a removed clip on the audio thread: no "
          "allocation or lock",
          "[hear][engine][realtime][rt-guard]")
{
    if constexpr (pun::engine::audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        EngineConfig config = manual_config();
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        engine.set_cue_output(2);
        engine.prepare(rate, 512);
        engine.publish(0, dc_instrument(0.25f));
        engine.publish(1, dc_instrument(-0.25f));
        ClipContents many;
        many.beats = 1;
        for (ClipTick t = 0; t < 960; t += 60) {
            many.notes.push_back(note(t, 30));
        }
        std::vector<ClipId> ids{engine.clip_store().create(many), engine.clip_store().create(one_note(0, 3840))};
        (void)engine.push_command(Command::make_transport(TransportAction::start));
        for (int round = 0; round < 30; ++round) {
            switch (round % 7) {
            case 0:
                REQUIRE(engine.start_hear(round % 2, ids[0]));
                break;
            case 1:
                REQUIRE(engine.start_hear(1, ids[1])); // replaces it
                break;
            case 2:
                REQUIRE(engine.stop_hear());
                break;
            case 3:
                REQUIRE(engine.start_hear(0, ids.back()));
                REQUIRE(engine.stop_all(LaunchQuantize::bar));
                break;
            case 4:
                REQUIRE(engine.start_hear(0, ids[0]));
                REQUIRE(engine.panic());
                break;
            case 5:
                REQUIRE(engine.start_hear(0, ids.back()));
                engine.publish(0, dc_instrument(0.125f)); // a new snapshot under its voices
                break;
            default:
                (void)engine.clip_store().remove(ids.back());
                ids.back() = engine.clip_store().create(many);
                REQUIRE(engine.start_hear(1, ids.back()));
                break;
            }
            engine.set_export(round == 26);
            if (round == 15) {
                (void)engine.push_command(Command::make_transport(TransportAction::stop));
            }
            for (int b = 0; b < 40; ++b) {
                float* outputs[4]{};
                std::vector<float> buffers[4];
                for (std::uint32_t c = 0; c < 4; ++c) {
                    buffers[c].assign(512, 0.0f);
                    outputs[c] = buffers[c].data();
                }
                engine.render(nullptr, 0, outputs, round % 3 == 0 ? 2u : 4u, 512);
                Event e{};
                while (engine.pop_event(e)) {
                }
            }
        }
        CHECK(log.total() == 0);
    }
}
