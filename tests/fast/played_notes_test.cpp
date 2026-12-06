// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// MIDI always listening (issue #34, ADR 0056): each track keeps the live
// notes played on it (as played, before MIDI FX; not clip notes) at their
// exact frames, with pitch, velocity and song position, in a preallocated
// ring the audio thread writes without allocating; another thread reads it
// without blocking or tearing; notes older than the window are dropped.

#include "support/offline_render.hpp"
#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/clip.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/played_notes.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <cstdint>
#include <thread>
#include <vector>

using pun::engine::ClipContents;
using pun::engine::ClipId;
using pun::engine::ClipNote;
using pun::engine::Command;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::PlayedEvent;
using pun::engine::PlayedNote;
using pun::engine::PlayedNotesBuffer;
using pun::engine::TransportAction;
using pun::test::BlockSizes;
using pun::test::OfflineRenderOptions;
using pun::test::Script;

namespace {

constexpr double rate = 48000.0;
constexpr double frames_per_beat = 24000.0; // 120 BPM at 48 kHz

EngineConfig manual_config()
{
    EngineConfig config = pun::test::manual_pitch_cache({}, 0);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    return config;
}

PlayedEvent event(std::int64_t time, std::uint8_t pitch, bool on, float velocity = 1.0f)
{
    PlayedEvent e;
    e.sample_time = time;
    e.beat = static_cast<double>(time) / frames_per_beat;
    e.pitch = pitch;
    e.on = on;
    e.velocity = on ? velocity : 0.0f;
    return e;
}

std::vector<PlayedEvent> read_all(const PlayedNotesBuffer& b)
{
    std::vector<PlayedEvent> out;
    b.read(out);
    return out;
}

void render(Engine& engine, std::int64_t frames, BlockSizes blocks, Script script)
{
    OfflineRenderOptions options;
    options.channels = 1;
    options.blocks = std::move(blocks);
    options.script = std::move(script);
    (void)pun::test::render_offline(engine, frames, options);
}

} // namespace

TEST_CASE("played notes: the ring keeps the last events and drops the oldest when full", "[played-notes]")
{
    PlayedNotesBuffer b(8);
    CHECK(read_all(b).empty());
    for (int i = 0; i < 5; ++i) {
        b.write(event(i * 10, static_cast<std::uint8_t>(60 + i), i % 2 == 0, 0.5f));
    }
    std::vector<PlayedEvent> got = read_all(b);
    REQUIRE(got.size() == 5);
    CHECK(got[0].sample_time == 0);
    CHECK(got[0].pitch == 60);
    CHECK(got[0].on);
    CHECK(got[0].velocity == 0.5f);
    CHECK(got[1].on == false);
    CHECK(got[1].velocity == 0.0f);
    CHECK(got[4].sample_time == 40);
    CHECK(got[4].beat == Catch::Approx(40.0 / frames_per_beat));

    for (int i = 5; i < 20; ++i) {
        b.write(event(i * 10, static_cast<std::uint8_t>(60 + i), true));
    }
    got = read_all(b);
    REQUIRE(got.size() == 7); // capacity - 1: the slot the writer writes next is not held
    CHECK(got.front().sample_time == 130);
    CHECK(got.back().sample_time == 190);
    CHECK(b.written() == 20);

    b.clear();
    CHECK(read_all(b).empty());
    b.write(event(5, 61, true));
    got = read_all(b);
    REQUIRE(got.size() == 1);
    CHECK(got[0].sample_time == 5);
}

TEST_CASE("played notes: ons pair with their offs; open notes are held; the range keeps what sounds in it",
          "[played-notes]")
{
    const std::vector<PlayedEvent> events = {
        event(0, 62, false),          // an off whose on was dropped: ignored
        event(100, 60, true, 0.8f),
        event(200, 64, true),
        event(300, 60, false),
        event(400, 64, true, 0.3f),   // 64 again: ends the first 64 here
        event(500, 67, true),         // never released: held
        event(600, 64, false),
    };
    std::vector<PlayedNote> notes = pun::engine::pair_played_notes(events, -1.0, 1.0);
    REQUIRE(notes.size() == 4);
    CHECK(notes[0].pitch == 60);
    CHECK(notes[0].velocity == 0.8f);
    CHECK(notes[0].on_time == 100);
    CHECK(notes[0].off_time == 300);
    CHECK_FALSE(notes[0].held);
    CHECK(notes[1].pitch == 64);
    CHECK(notes[1].on_time == 200);
    CHECK(notes[1].off_time == 400);
    CHECK(notes[2].pitch == 64);
    CHECK(notes[2].velocity == 0.3f);
    CHECK(notes[2].off_time == 600);
    CHECK(notes[3].pitch == 67);
    CHECK(notes[3].held);

    // [beat of frame 350, beat of frame 550): the 60 ended before; 64 (2nd)
    // and the held 67 sound in it; the first 64 ended at 400 (after 350).
    const double b350 = 350.0 / frames_per_beat;
    const double b550 = 550.0 / frames_per_beat;
    notes = pun::engine::pair_played_notes(events, b350, b550);
    REQUIRE(notes.size() == 3);
    CHECK(notes[0].on_time == 200);
    CHECK(notes[1].on_time == 400);
    CHECK(notes[2].pitch == 67);
    // Before frame 450: the 67 (on at 500) is not in it.
    notes = pun::engine::pair_played_notes(events, b350, 450.0 / frames_per_beat);
    CHECK(notes.size() == 2);
}

TEST_CASE("played notes: live notes are recorded on their track at their exact frames, at any block size",
          "[played-notes][engine]")
{
    for (const std::uint32_t seed : {1u, 2u, 3u}) {
        Engine engine(manual_config());
        engine.prepare(rate, 512);
        engine.publish(0, pun::test::sampler_snapshot(pun::test::dc_sample(0.1f, 48000), 60,
                                                      pun::test::instant_envelope()));
        Script script;
        script.push_back({1001, Command::make_note_on(60, 0.75f)});         // selected: track 0
        script.push_back({5003, Command::make_note_on(64, 0.5f, 0, 3)});     // track 3, explicit
        script.push_back({7777, Command::make_note_off(64, 0, 3)});
        render(engine, 20'000, BlockSizes::random(1, 512, seed), script);
        REQUIRE(engine.select_track(5));
        // Continues from frame 20'000 (script times are absolute).
        render(engine, 30'000, BlockSizes::random(1, 512, seed + 10),
               {{30'011, Command::make_note_off(60)},        // to track 0, where its on went
                {30'500, Command::make_note_on(61, 1.0f)},   // to track 5, selected now
                {40'000, Command::make_note_on(61, 0.0f)}}); // velocity 0: its note off

        std::vector<PlayedEvent> t0 = read_all(*engine.played_notes(0));
        REQUIRE(t0.size() == 2);
        CHECK(t0[0].sample_time == 1001);
        CHECK(t0[0].pitch == 60);
        CHECK(t0[0].on);
        CHECK(t0[0].velocity == 0.75f);
        CHECK(t0[0].beat == Catch::Approx(1001.0 / frames_per_beat));
        CHECK_FALSE(t0[0].playing);
        CHECK(t0[1].sample_time == 30'011);
        CHECK_FALSE(t0[1].on);

        std::vector<PlayedEvent> t3 = read_all(*engine.played_notes(3));
        REQUIRE(t3.size() == 2);
        CHECK(t3[0].sample_time == 5003);
        CHECK(t3[1].sample_time == 7777);
        CHECK(t3[1].beat == Catch::Approx(7777.0 / frames_per_beat));

        std::vector<PlayedEvent> t5 = read_all(*engine.played_notes(5));
        REQUIRE(t5.size() == 2);
        CHECK(t5[0].sample_time == 30'500);
        CHECK(t5[0].pitch == 61);
        CHECK(t5[1].sample_time == 40'000);

        const std::vector<PlayedNote> notes = engine.notes_played(0, 0.0, 100.0);
        REQUIRE(notes.size() == 1);
        CHECK(notes[0].on_time == 1001);
        CHECK(notes[0].off_time == 30'011);
        CHECK(engine.notes_played(99, 0.0, 100.0).empty());
        CHECK(engine.played_notes(99) == nullptr);
    }
}

TEST_CASE("played notes: the song position is kept while stopped (grid beats) and while playing (transport beats)",
          "[played-notes][engine]")
{
    Engine engine(manual_config());
    engine.prepare(rate, 256);
    // Stopped, then PLAY at 30'000 (armed: starts on the bar line at beat 4,
    // frame 96'000), notes before and after it.
    render(engine, 200'000, BlockSizes::random(1, 256, 7),
           {{12'000, Command::make_note_on(60, 1.0f)},
            {30'000, Command::make_transport(TransportAction::start)},
            {50'000, Command::make_note_off(60)},
            {96'000 + 6000, Command::make_note_on(62, 1.0f)},
            {96'000 + 18'000, Command::make_note_off(62)}});
    const std::vector<PlayedEvent> e = read_all(*engine.played_notes(0));
    REQUIRE(e.size() == 4);
    CHECK(e[0].beat == Catch::Approx(0.5));
    CHECK_FALSE(e[0].playing);
    CHECK(e[0].song_beat == 0.0);
    CHECK(e[2].beat == Catch::Approx(4.25));
    CHECK(e[2].playing);
    CHECK(e[2].song_beat == Catch::Approx(0.25));
    CHECK(e[3].song_beat == Catch::Approx(0.75));

    const std::vector<PlayedNote> notes = engine.notes_played(0, 0.0, 8.0);
    REQUIRE(notes.size() == 2);
    CHECK(notes[0].on_beat == Catch::Approx(0.5));
    CHECK_FALSE(notes[0].on_playing);
    CHECK(notes[1].on_playing);
    CHECK(notes[1].on_song_beat == Catch::Approx(0.25));
    CHECK(notes[1].off_song_beat == Catch::Approx(0.75));
}

TEST_CASE("played notes: clip notes and the note SET ROOT takes are not recorded", "[played-notes][engine]")
{
    Engine engine(manual_config());
    engine.prepare(rate, 512);
    engine.publish(0, pun::test::sampler_snapshot(pun::test::dc_sample(0.1f, 480000), 60,
                                                  pun::test::instant_envelope()));
    ClipContents c;
    c.beats = 4;
    for (int i = 0; i < 4; ++i) {
        ClipNote n;
        n.pitch = 60;
        n.start = static_cast<pun::engine::ClipTick>(i * 960);
        n.length = 480;
        n.velocity = 100;
        c.notes.push_back(n);
    }
    const ClipId id = engine.clip_store().create(c);
    engine.arm_set_root(true);
    render(engine, 200'000, BlockSizes::random(1, 512, 3),
           {{0, Command::make_transport(TransportAction::start)},
            {0, Command::make_play_clip(0, id)},
            {1000, Command::make_note_on(67, 1.0f)},  // taken by SET ROOT
            {2000, Command::make_note_off(67)},
            {50'000, Command::make_note_on(48, 0.6f)}, // played live over the clip
            {60'000, Command::make_note_off(48)}});
    const std::vector<PlayedEvent> e = read_all(*engine.played_notes(0));
    REQUIRE(e.size() == 2);
    CHECK(e[0].pitch == 48);
    CHECK(e[0].sample_time == 50'000);
    CHECK(e[1].sample_time == 60'000);
}

TEST_CASE("played notes: notes older than the window are dropped", "[played-notes][engine]")
{
    EngineConfig config = manual_config();
    config.played_notes_bars = 2; // 8 beats at 4/4
    Engine engine(config);
    engine.prepare(rate, 512);
    // A note each beat for 16 beats, 1/8 long; one held from beat 1.
    Script script;
    script.push_back({24'000 + 100, Command::make_note_on(50, 1.0f)});
    for (int b = 0; b < 16; ++b) {
        const std::int64_t at = static_cast<std::int64_t>(b) * 24'000;
        script.push_back({at, Command::make_note_on(60, 1.0f)});
        script.push_back({at + 6000, Command::make_note_off(60)});
    }
    render(engine, 16 * 24'000, BlockSizes::fixed(480), script);
    const double now = engine.grid_beat_position();
    REQUIRE(now > 15.9);
    CHECK(engine.played_window_beats() == Catch::Approx(8.0));
    const std::vector<PlayedNote> notes = engine.notes_played(0, 0.0, 100.0);
    // The held 50 (on at beat 1, still sounding), and the 60s of the last 8 beats.
    REQUIRE(notes.size() == 9);
    CHECK(notes[0].pitch == 50);
    CHECK(notes[0].held);
    for (std::size_t i = 1; i < notes.size(); ++i) {
        CHECK(notes[i].pitch == 60);
        CHECK(notes[i].off_beat > now - 8.0);
    }
    // The ring itself still holds them all.
    CHECK(read_all(*engine.played_notes(0)).size() == 33);
}

TEST_CASE("played notes: reading while the writer writes never tears and never blocks it", "[played-notes]")
{
    PlayedNotesBuffer b(64); // small: the writer laps the reader often
    constexpr std::int64_t total = 400'000;
    std::atomic<bool> done{false};
    std::thread writer([&] {
        for (std::int64_t i = 0; i < total; ++i) {
            PlayedEvent e;
            e.sample_time = i;
            e.beat = static_cast<double>(i) * 0.25;
            e.song_beat = static_cast<double>(i) * 0.5;
            e.pitch = static_cast<std::uint8_t>(i % 128);
            e.on = i % 2 == 0;
            e.playing = i % 3 == 0;
            e.velocity = static_cast<float>(i % 100) / 100.0f;
            b.write(e);
        }
        done.store(true);
    });
    std::size_t reads = 0;
    std::size_t bad = 0;
    std::vector<PlayedEvent> out;
    while (!done.load() || reads < 10) {
        out.clear();
        b.read(out);
        ++reads;
        for (std::size_t k = 0; k < out.size(); ++k) {
            const PlayedEvent& e = out[k];
            const std::int64_t i = e.sample_time;
            const bool ok = e.beat == static_cast<double>(i) * 0.25 && e.song_beat == static_cast<double>(i) * 0.5 &&
                            e.pitch == static_cast<std::uint8_t>(i % 128) && e.on == (i % 2 == 0) &&
                            e.playing == (i % 3 == 0) && e.velocity == static_cast<float>(i % 100) / 100.0f &&
                            (k == 0 || i == out[k - 1].sample_time + 1);
            bad += ok ? 0u : 1u;
        }
        CHECK(out.size() <= 63);
    }
    writer.join();
    CHECK(bad == 0);
    out.clear();
    b.read(out);
    REQUIRE(out.size() == 63);
    CHECK(out.back().sample_time == total - 1);
}

TEST_CASE("played notes: recording on 16 tracks doesn't allocate or lock on the audio thread",
          "[played-notes][engine][realtime][rt-guard]")
{
    if constexpr (pun::engine::audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        EngineConfig config = manual_config();
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        engine.prepare(rate, 128);
        for (std::size_t t = 0; t < engine.track_count(); ++t) {
            engine.publish(t, pun::test::sampler_snapshot(pun::test::dc_sample(0.01f, 48000), 60,
                                                          pun::test::instant_envelope()));
        }
        REQUIRE(engine.push_command(Command::make_transport(TransportAction::start)));
        std::vector<float> l(128), r(128);
        float* outputs[] = {l.data(), r.data()};
        std::atomic<bool> done{false};
        std::thread reader([&] {
            while (!done.load()) {
                (void)engine.notes_played(3, 0.0, 1e9);
            }
        });
        pun::engine::Event e{};
        for (int b = 0; b < 3000; ++b) {
            const auto t = static_cast<std::uint8_t>(b % 16);
            const auto note = static_cast<std::uint8_t>(40 + b % 40);
            REQUIRE(engine.push_command(Command::make_note_on(note, 0.8f, 17, t)));
            REQUIRE(engine.push_command(Command::make_note_off(note, 90, t)));
            engine.render(outputs, 2, 128);
            while (engine.pop_event(e)) {
            }
        }
        done.store(true);
        reader.join();
        CHECK(log.total() == 0);
        // 3000 notes, 2 events each, spread over 16 tracks; the rings are
        // larger than that, so nothing was dropped.
        std::uint64_t written = 0;
        for (std::size_t t = 0; t < engine.track_count(); ++t) {
            written += engine.played_notes(t)->written();
        }
        CHECK(written == 6000);
        CHECK(engine.notes_played(3, 0.0, 1e9).size() > 10);
    } else {
        SUCCEED("guard compiled out in release builds");
    }
}
