// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The tape per sound (issue #443, ADR 0466 item 9, amends 0049): A and B
// each have their own tape (on, Length, Rewind, Mode), so each key has a
// tape per sound: A's can run out (its layer stops) while B plays on, and a
// note ends when both layers are done. A sample and an oscillator use their
// sound's tape. A set from before copies the track's tape onto both sounds,
// so they play as one tape, as before. Offline renders, no device.

#include "support/offline_render.hpp"
#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/amp_envelope.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/oscillator.hpp>
#include <pun/engine/project_snapshot.hpp>
#include <pun/engine/set_state.hpp>
#include <pun/engine/voice_pool.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <span>
#include <utility>
#include <vector>

using pun::engine::AmpEnvelope;
using pun::engine::Command;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::Event;
using pun::engine::EventType;
using pun::engine::OscWave;
using pun::engine::ProjectSnapshot;
using pun::engine::SoundSlot;
using pun::engine::TapeLength;
using pun::engine::TapeMode;
using pun::engine::VoiceInfo;
using pun::engine::VoicePositionEvent;
using pun::engine::ZoneLoop;
using pun::test::AudioBuffer;
using pun::test::BlockSizes;
using pun::test::OfflineRenderOptions;
using pun::test::Script;
using pun::test::ViolationLog;

namespace {

constexpr double rate48 = 48000.0;

AudioBuffer play(Engine& engine, std::int64_t frames, Script script = {}, std::vector<Event>* events = nullptr,
                 BlockSizes blocks = BlockSizes::fixed(128))
{
    for (auto& c : script) {
        c.time += engine.sample_time();
    }
    OfflineRenderOptions options;
    options.channels = 1;
    options.blocks = std::move(blocks);
    options.script = std::move(script);
    options.events = events;
    return pun::test::render_offline(engine, frames, options);
}

TapeLength tape_of(double length, double rewind = 0.0, TapeMode mode = TapeMode::restart)
{
    TapeLength t;
    t.on = true;
    t.length_seconds = length;
    t.rewind_seconds = rewind;
    t.mode = mode;
    return t;
}

// 220 Hz looped over whole periods (seamless): a held note sounds as long as it is held.
ZoneLoop whole_periods()
{
    ZoneLoop l;
    l.on = true;
    l.start = 12000;
    l.end = 12000 + 14 * 2400;
    l.crossfade_ms = 10.0;
    return l;
}

// A at 220 Hz and B at 330 Hz, both rooted at 60 and looped, both at the
// same level: note 60 plays both as they are.
std::unique_ptr<ProjectSnapshot> ab_zone()
{
    auto s = pun::test::sampler_snapshot(pun::test::sine_sample(220.0, rate48, 1.0, 0.5), 60,
                                         pun::test::instant_envelope());
    s->zone.loop = whole_periods();
    s->zone.b.sample = pun::test::sine_sample(330.0, rate48, 1.0, 0.5);
    s->zone.b.root_key = 60;
    s->zone.b.loop = ZoneLoop{true, 12000, 12000 + 11 * 1600, 10.0}; // 1600 frames: 11 periods of 330 Hz
    s->zone.balance = 0.5f;
    return s;
}

// The newest sounding voice of `note` in `layer` (its slot), or -1.
int voice_of(const Engine& engine, std::uint8_t note, SoundSlot layer)
{
    const auto& pool = engine.voices();
    int best = -1;
    std::int64_t newest = -1;
    for (std::size_t s = 0; s < pool.voice_count(); ++s) {
        const VoiceInfo i = pool.info(s, layer);
        if (i.stage != AmpEnvelope::Stage::idle && i.note == note && i.start_time > newest) {
            best = static_cast<int>(s);
            newest = i.start_time;
        }
    }
    return best;
}

double peak(std::span<const float> s)
{
    double m = 0.0;
    for (const float f : s) {
        m = std::max(m, std::fabs(static_cast<double>(f)));
    }
    return m;
}

} // namespace

TEST_CASE("tape per sound: B's tape is off by default and is not A's", "[tape][ab]")
{
    const pun::engine::SamplerZone z;
    CHECK_FALSE(z.tape_b.on);
    CHECK(&pun::engine::tape_of(z, SoundSlot::a) == &z.tape);
    CHECK(&pun::engine::tape_of(z, SoundSlot::b) == &z.tape_b);
    CHECK(pun::engine::SetTrack{}.tape_b == TapeLength{});
}

TEST_CASE("tape per sound: A on tape stops at its length while an untaped B plays on; the note ends with B",
          "[tape][ab]")
{
    Engine engine(pun::test::manual_pitch_cache({}, 0));
    engine.set_master_limit_on(false); // timing: no limiter delay (issue #51)
    engine.prepare(rate48, 128);
    auto s = ab_zone();
    s->zone.tape = tape_of(0.25, 60.0); // 12000 frames; rewinds slowly
    engine.publish(std::move(s));
    const auto& pool = engine.voices();

    const AudioBuffer held = play(engine, 24000, {{0, Command::make_note_on(60, 1.0f)}});
    CHECK(voice_of(engine, 60, SoundSlot::a) == -1); // A's tape ran out
    const int slot = voice_of(engine, 60, SoundSlot::b);
    REQUIRE(slot >= 0);
    CHECK(pool.info(static_cast<std::size_t>(slot), SoundSlot::b).tape_left == -1); // B has no tape
    CHECK(pool.active_voices() == 1); // the pair goes on with B
    CHECK(pool.tape_ends() == 1);
    // A and B both sound before A's tape end; B alone after it (330 Hz at
    // B's share of the balance).
    const auto out = std::span<const float>(held.channels[0]);
    CHECK(peak(out.subspan(2000, 9000)) > 0.5);
    const double after = peak(out.subspan(13000, 10000));
    CHECK(after > 0.3);
    CHECK(after < 0.4);
    const std::int64_t now = engine.sample_time();
    CHECK(pool.key_tape_left(0, 60, now, SoundSlot::a) == 0);
    CHECK(pool.key_tape_left(0, 60, now, SoundSlot::b) == -1);

    // Struck again with A out of tape: B sounds alone.
    (void)play(engine, 256, {{0, Command::make_note_off(60)}, {128, Command::make_note_on(60, 1.0f)}});
    CHECK(voice_of(engine, 60, SoundSlot::a) == -1);
    CHECK(voice_of(engine, 60, SoundSlot::b) >= 0);

    // The note off ends the note with B's (instant) release.
    (void)play(engine, 512, {{0, Command::make_note_off(60)}});
    CHECK(pool.active_voices() == 0);
}

TEST_CASE("tape per sound: B on tape stops while A plays on; out of tape in both, the key does not sound",
          "[tape][ab]")
{
    Engine engine(pun::test::manual_pitch_cache({}, 0));
    engine.set_master_limit_on(false);
    engine.prepare(rate48, 128);
    auto s = ab_zone();
    s->zone.tape = tape_of(0.5, 60.0);   // 24000 frames
    s->zone.tape_b = tape_of(0.25, 60.0); // 12000 frames
    engine.publish(std::move(s));
    const auto& pool = engine.voices();

    (void)play(engine, 18000, {{0, Command::make_note_on(60, 1.0f)}});
    CHECK(voice_of(engine, 60, SoundSlot::a) >= 0);
    CHECK(voice_of(engine, 60, SoundSlot::b) == -1);
    const auto a_slot = static_cast<std::size_t>(voice_of(engine, 60, SoundSlot::a));
    CHECK(pool.info(a_slot, SoundSlot::a).tape_left == 24000 - 18000);
    (void)play(engine, 8000);
    CHECK(pool.active_voices() == 0); // A's tape ended it too
    CHECK(pool.tape_ends() == 2);     // one per layer that ran out on its own

    // Both out of tape: nothing sounds.
    (void)play(engine, 256, {{0, Command::make_note_off(60)}, {128, Command::make_note_on(60, 1.0f)}});
    CHECK(pool.active_voices() == 0);
}

TEST_CASE("tape per sound: an oscillator B uses its own tape", "[tape][ab][osc]")
{
    Engine engine(pun::test::manual_pitch_cache({}, 0));
    engine.set_master_limit_on(false);
    engine.prepare(rate48, 128);
    auto s = ab_zone();
    s->zone.b = pun::engine::SamplerSound{};
    s->zone.b.osc.wave = OscWave::sine;
    s->zone.tape_b = tape_of(0.1); // 4800 frames
    engine.publish(std::move(s));
    (void)play(engine, 9600, {{0, Command::make_note_on(60, 1.0f)}});
    CHECK(voice_of(engine, 60, SoundSlot::b) == -1);
    CHECK(voice_of(engine, 60, SoundSlot::a) >= 0);
    CHECK(engine.voices().tape_ends() == 1);
}

TEST_CASE("tape per sound: each sound rewinds at its own speed", "[tape][ab][rewind]")
{
    Engine engine(pun::test::manual_pitch_cache({}, 0));
    engine.prepare(rate48, 128);
    auto s = ab_zone();
    s->zone.tape = tape_of(1.0, 2.0);   // a whole tape rewinds in 2 s
    s->zone.tape_b = tape_of(1.0, 0.0); // at once
    engine.publish(std::move(s));
    const auto& pool = engine.voices();
    // Held 0.6 s, up 0.4 s: A has rewound 0.2 s (0.6 s left), B all of it.
    (void)play(engine, 28800 + 19200, {{0, Command::make_note_on(60, 1.0f)}, {28800, Command::make_note_off(60)}});
    const std::int64_t now = engine.sample_time();
    CHECK(pool.key_tape_left(0, 60, now, SoundSlot::a) == 48000 - 19200);
    CHECK(pool.key_tape_left(0, 60, now, SoundSlot::b) == 48000);

    // Struck now: A stops after its 0.6 s, B plays its whole second.
    (void)play(engine, 28800 + 2000, {{0, Command::make_note_on(60, 1.0f)}});
    CHECK(voice_of(engine, 60, SoundSlot::a) == -1);
    const int b = voice_of(engine, 60, SoundSlot::b);
    REQUIRE(b >= 0);
    CHECK(pool.info(static_cast<std::size_t>(b), SoundSlot::b).tape_left == 48000 - 28800 - 2000);
}

TEST_CASE("tape per sound: RESUME on A and RESTART on B, each layer from its own tape", "[tape][ab][resume]")
{
    Engine engine(pun::test::manual_pitch_cache({}, 0));
    engine.prepare(rate48, 128);
    auto s = ab_zone();
    s->zone.loop = ZoneLoop{};   // straight reads: the position is the tape time
    s->zone.b.loop = ZoneLoop{};
    s->zone.tape = tape_of(1.0, 60.0, TapeMode::resume);
    s->zone.tape_b = tape_of(1.0, 60.0, TapeMode::restart);
    engine.publish(std::move(s));
    const auto& pool = engine.voices();

    (void)play(engine, 9600, {{0, Command::make_note_on(60, 1.0f)}});
    (void)play(engine, 128, {{0, Command::make_note_off(60)}});
    const std::int64_t now = engine.sample_time();
    const double a_at = pool.key_position(0, 60, now, SoundSlot::a);
    CHECK(std::fabs(a_at - 9600.0) < 4.0); // 128 frames up rewind 128 / 60 of a frame
    CHECK(std::isnan(pool.key_position(0, 60, now, SoundSlot::b))); // RESTART keeps no path

    (void)play(engine, 128, {{0, Command::make_note_on(60, 1.0f)}});
    const int a = voice_of(engine, 60, SoundSlot::a);
    const int b = voice_of(engine, 60, SoundSlot::b);
    REQUIRE(a >= 0);
    REQUIRE(b >= 0);
    CHECK(std::fabs(pool.info(static_cast<std::size_t>(a), SoundSlot::a).position - (a_at + 128.0)) < 1e-6);
    CHECK(std::fabs(pool.info(static_cast<std::size_t>(b), SoundSlot::b).position - 128.0) < 1e-6);
}

TEST_CASE("tape per sound: a set from before (the same tape on A and B) plays as one tape per key", "[tape][ab]")
{
    // An old set's track tape is copied onto both sounds (the set file's
    // reader, set_file_test): A and B then run, rewind and run out together,
    // as the one tape per key did, and the note ends once.
    for (const TapeMode mode : {TapeMode::restart, TapeMode::resume}) {
        INFO("mode " << static_cast<int>(mode));
        Engine engine(pun::test::manual_pitch_cache({}, 0));
        engine.set_master_limit_on(false);
        engine.prepare(rate48, 128);
        auto s = ab_zone();
        s->zone.tape = tape_of(0.3, 0.6, mode);
        s->zone.tape_b = s->zone.tape;
        engine.publish(std::move(s));
        const auto& pool = engine.voices();
        std::vector<Event> events;
        (void)play(engine, 48000,
                   {{0, Command::make_note_on(60, 1.0f)},
                    {6000, Command::make_note_off(60)},
                    {9000, Command::make_note_on(60, 1.0f)},
                    {9000, Command::make_note_on(64, 1.0f)},
                    {20000, Command::make_note_off(64)},
                    {21000, Command::make_note_on(64, 1.0f)}},
                   &events, BlockSizes::random(1, 300, 5));
        CHECK(pool.active_voices() == 0);
        CHECK(pool.tape_ends() == 2); // one per note, not per layer
        const std::int64_t now = engine.sample_time();
        for (const std::uint8_t note : {std::uint8_t{60}, std::uint8_t{64}}) {
            CHECK(pool.key_tape_left(0, note, now, SoundSlot::a) == pool.key_tape_left(0, note, now, SoundSlot::b));
        }
        // Every round: each note's A and B report the same tape left.
        std::size_t pairs = 0;
        for (std::size_t i = 0; i < events.size(); ++i) {
            if (events[i].type != EventType::voice_position) {
                continue;
            }
            const VoicePositionEvent& p = events[i].payload.voice_position;
            for (std::size_t j = i + 1; j < events.size() && events[j].sample_time == events[i].sample_time; ++j) {
                if (events[j].type != EventType::voice_position) {
                    continue;
                }
                const VoicePositionEvent& q = events[j].payload.voice_position;
                if (q.slot() == p.slot() && q.note == p.note && q.is_b() != p.is_b() && p.count > 0 && q.count > 0) {
                    CHECK(q.tape_left_ms == p.tape_left_ms);
                    ++pairs;
                }
            }
        }
        CHECK(pairs > 10);
    }
}

TEST_CASE("tape per sound: 64 voices with A and B on different tapes, running out and rewinding, run under the "
          "audio-thread guard",
          "[tape][ab][realtime][rt-guard]")
{
    ViolationLog log;
    EngineConfig config = pun::test::manual_pitch_cache({}, 0);
    config.violation_handler = &ViolationLog::record;
    config.violation_context = &log;
    Engine engine(config);
    engine.prepare(rate48, 128);
    auto base = ab_zone();
    base->zone.amp = pun::engine::AmpEnvelopeSettings{};
    engine.publish(std::make_unique<ProjectSnapshot>(*base));
    std::vector<std::uint8_t> keys;
    for (std::uint8_t k = 30; k < 94; ++k) {
        keys.push_back(k);
    }
    pun::test::fill_pitch_cache(engine, keys);
    for (int round = 0; round < 12; ++round) {
        auto s = std::make_unique<ProjectSnapshot>(*base);
        s->zone.tape = tape_of(0.03 + 0.01 * (round % 4), 0.1, round % 2 == 0 ? TapeMode::resume : TapeMode::restart);
        s->zone.tape_b = tape_of(0.05, 0.05 * (round % 3), round % 3 == 0 ? TapeMode::resume : TapeMode::restart);
        s->zone.tape_b.on = round % 5 != 4;
        engine.publish(std::move(s));
        Script script;
        for (std::uint32_t i = 0; i < 64; ++i) {
            const auto note = static_cast<std::uint8_t>(30 + i);
            script.push_back({static_cast<std::int64_t>(i * 7 % 300), Command::make_note_on(note, 0.5f)});
            script.push_back(
                {static_cast<std::int64_t>(600 + (i * 131 + static_cast<std::uint32_t>(round) * 17) % 3000),
                 Command::make_note_off(note)});
        }
        (void)play(engine, 4000, script, nullptr, BlockSizes::random(1, 128, 11 + static_cast<std::uint32_t>(round)));
    }
    CHECK(engine.voices().tape_ends() > 100);
    CHECK(log.total() == 0);
}
