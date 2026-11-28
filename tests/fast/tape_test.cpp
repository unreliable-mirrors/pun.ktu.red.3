// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Tape length (issue #23, ADR 0006, 0010, 0047): each key has a strip of
// tape. It runs in real time while the key is down and rewinds while it is
// up; a note stops when its tape runs out, whatever it is doing, with the
// stolen voice's ~1 ms fade ending exactly there. Each sounding voice's tape
// left goes out in its voice_position events.

#include "support/offline_render.hpp"
#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/amp_envelope.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/event.hpp>
#include <pun/engine/project_snapshot.hpp>
#include <pun/engine/sample.hpp>
#include <pun/engine/voice_pool.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <span>
#include <utility>
#include <vector>

using pun::engine::AmpEnvelopeSettings;
using pun::engine::Command;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::Event;
using pun::engine::EventType;
using pun::engine::KeySource;
using pun::engine::PlayDirection;
using pun::engine::Sample;
using pun::engine::TapeLength;
using pun::engine::VoicePositionEvent;
using pun::engine::ZoneLoop;
using pun::test::AudioBuffer;
using pun::test::BlockSizes;
using pun::test::OfflineRenderOptions;
using pun::test::Script;
using pun::test::ViolationLog;

namespace {

constexpr double rate48 = 48000.0;

AudioBuffer play(Engine& engine, std::int64_t frames, Script script = {}, std::uint32_t channels = 1,
                 BlockSizes blocks = BlockSizes::fixed(128), std::vector<Event>* events = nullptr)
{
    for (auto& c : script) {
        c.time += engine.sample_time();
    }
    OfflineRenderOptions options;
    options.channels = channels;
    options.blocks = std::move(blocks);
    options.script = std::move(script);
    options.events = events;
    return pun::test::render_offline(engine, frames, options);
}

struct Zone {
    std::shared_ptr<const Sample> sample;
    TapeLength tape;
    ZoneLoop loop;
    PlayDirection direction = PlayDirection::forward;
    std::uint8_t root = 60;
    AmpEnvelopeSettings amp = pun::test::instant_envelope();
};

void publish(Engine& engine, const Zone& z)
{
    auto s = pun::test::sampler_snapshot(z.sample, z.root, z.amp);
    s->zone.tape = z.tape;
    s->zone.loop = z.loop;
    s->zone.direction = z.direction;
    engine.publish(std::move(s));
}

TapeLength tape_of(double length, double rewind = 0.0)
{
    TapeLength t;
    t.on = true;
    t.length_seconds = length;
    t.rewind_seconds = rewind;
    return t;
}

// A 220 Hz sine, A = 0.5, 1 s, looped over its middle (whole periods, so the
// loop is seamless): a held note sounds for as long as it is held.
std::shared_ptr<const Sample> looping_sine()
{
    return pun::test::sine_sample(220.0, rate48, 1.0, 0.5);
}

ZoneLoop whole_periods()
{
    ZoneLoop l;
    l.on = true;
    l.start = 12000;
    l.end = 12000 + 14 * 2400; // 2400 frames are 11 periods of 220 Hz at 48 kHz
    l.crossfade_ms = 10.0;
    return l;
}

// The first frame from which s is silent (s.size() if it never is).
std::size_t silent_from(std::span<const float> s)
{
    std::size_t i = s.size();
    while (i > 0 && s[i - 1] == 0.0f) {
        --i;
    }
    return i;
}

double max_step(std::span<const float> s, std::size_t from, std::size_t to)
{
    double m = 0.0;
    for (std::size_t i = std::max<std::size_t>(from, 1); i < to && i < s.size(); ++i) {
        m = std::max(m, std::fabs(static_cast<double>(s[i]) - static_cast<double>(s[i - 1])));
    }
    return m;
}

std::vector<Event> positions_of(const std::vector<Event>& events)
{
    std::vector<Event> out;
    for (const Event& e : events) {
        if (e.type == EventType::voice_position) {
            out.push_back(e);
        }
    }
    return out;
}

} // namespace

TEST_CASE("tape length is off by default; on, it defaults to 8 s with no rewind (ADR 0010)", "[tape]")
{
    const TapeLength t;
    CHECK(!t.on);
    CHECK(t.length_seconds == 8.0);
    CHECK(t.rewind_seconds == 0.0);
    CHECK(pun::engine::SamplerZone{}.tape.on == false);

    // Off: a held looping note plays past 8 s. On with the defaults: it
    // stops at exactly 8 s.
    for (const bool on : {false, true}) {
        Engine engine(pun::test::manual_pitch_cache({}, 0));
        engine.set_master_limit_on(false); // timing / bit-exact MAIN: no limiter delay (issue #51)
        engine.prepare(rate48, 128);
        Zone z{looping_sine()};
        z.loop = whole_periods();
        z.tape.on = on;
        publish(engine, z);
        const AudioBuffer out = play(engine, 9 * 48000, {{100, Command::make_note_on(60, 1.0f)}});
        const std::size_t end = silent_from(out.channels[0]);
        INFO("tape " << on << ": silent from " << end);
        if (on) {
            CHECK(end <= 100 + 8 * 48000);
            CHECK(end > 100 + 8 * 48000 - 48); // the fade's last frames are its quietest
            CHECK(engine.voices().active_voices() == 0);
            CHECK(engine.voices().tape_ends() == 1);
        } else {
            CHECK(end == out.channels[0].size());
            CHECK(engine.voices().active_voices() == 1);
        }
    }
}

TEST_CASE("a held looping note stops after exactly its tape, with a 1 ms fade, for root, cached and live keys, "
          "in every direction and for any block sizes",
          "[tape][clicks]")
{
    const std::int64_t on_at = 1000;
    const std::int64_t tape = 24000; // 0.5 s
    for (const KeySource want : {KeySource::root, KeySource::cached, KeySource::live}) {
        for (const PlayDirection d : {PlayDirection::forward, PlayDirection::reverse, PlayDirection::ping_pong}) {
            std::vector<float> first;
            for (int split = 0; split < 2; ++split) {
                Engine engine(pun::test::manual_pitch_cache({}, 12));
                engine.set_master_limit_on(false); // timing / bit-exact MAIN: no limiter delay (issue #51)
                engine.prepare(rate48, 128);
                Zone z{looping_sine(), tape_of(0.5)};
                z.loop = whole_periods();
                z.direction = d;
                publish(engine, z);
                const std::uint8_t note = want == KeySource::root ? 60 : 64;
                if (want == KeySource::cached) {
                    pun::test::fill_pitch_cache(engine, {64});
                }
                const BlockSizes blocks = split == 0 ? BlockSizes::fixed(128) : BlockSizes::random(1, 512, 7);
                const AudioBuffer out = play(engine, 40000, {{on_at, Command::make_note_on(note, 1.0f)}}, 1, blocks);
                const auto s = std::span<const float>(out.channels[0]);
                INFO("source " << static_cast<int>(want) << ", direction " << static_cast<int>(d) << ", split " << split);
                CHECK(engine.voices().tape_ends() == 1);
                CHECK(engine.voices().active_voices() == 0);
                const std::size_t end = silent_from(s);
                CHECK(end <= static_cast<std::size_t>(on_at + tape));
                CHECK(end > static_cast<std::size_t>(on_at + tape - 48));
                // No click: the fade steps no more than the steady sound.
                const auto fade_from = static_cast<std::size_t>(on_at + tape - 48);
                const double steady = max_step(s, fade_from - 6000, fade_from - 100);
                const double fade = max_step(s, fade_from - 2, fade_from + 60);
                std::printf("tape end, source %d direction %d: max |step| %.5f in the fade, %.5f steady\n",
                            static_cast<int>(want), static_cast<int>(d), fade, steady);
                CHECK(steady > 0.005);
                CHECK(fade < 1.5 * steady);
                if (split == 0) {
                    first = out.channels[0];
                } else {
                    CHECK(out.channels[0] == first); // the end does not depend on how the render is split
                }
            }
        }
    }
}

TEST_CASE("the tape stops a note whatever it is doing: attack, release, a one-shot past its tape", "[tape]")
{
    struct Case {
        const char* what;
        AmpEnvelopeSettings amp;
        std::int64_t off; // < 0: held
    };
    AmpEnvelopeSettings long_attack = pun::test::instant_envelope();
    long_attack.attack_seconds = 2.0;
    AmpEnvelopeSettings long_release = pun::test::instant_envelope();
    long_release.release_seconds = 5.0;
    for (const Case& c : {Case{"in its attack", long_attack, -1}, Case{"in its release", long_release, 6000},
                          Case{"unlooped, held", pun::test::instant_envelope(), -1}}) {
        INFO(c.what);
        Engine engine(pun::test::manual_pitch_cache({}, 0));
        engine.set_master_limit_on(false); // timing / bit-exact MAIN: no limiter delay (issue #51)
        engine.prepare(rate48, 128);
        Zone z{looping_sine(), tape_of(0.25)}; // 12000 frames
        z.amp = c.amp;
        publish(engine, z);
        Script script{{0, Command::make_note_on(60, 1.0f)}};
        if (c.off >= 0) {
            script.push_back({c.off, Command::make_note_off(60)});
        }
        const AudioBuffer out = play(engine, 30000, script);
        const std::size_t end = silent_from(out.channels[0]);
        CHECK(end <= 12000);
        CHECK(end > 12000 - 48);
        CHECK(engine.voices().tape_ends() == 1);
    }
}

TEST_CASE("the tape rewinds while the key is up: a note struck before it is back gets the tape that is left",
          "[tape][rewind]")
{
    Engine engine(pun::test::manual_pitch_cache({}, 0));
    engine.set_master_limit_on(false); // timing / bit-exact MAIN: no limiter delay (issue #51)
    engine.prepare(rate48, 128);
    Zone z{looping_sine(), tape_of(1.0, 2.0)}; // 48000 frames; a whole tape rewinds in 2 s
    z.loop = whole_periods();
    publish(engine, z);
    const auto& pool = engine.voices();

    // Held 0.6 s: 28800 frames used. Up for 0.4 s: 0.4 x (1 / 2) = 0.2 s
    // rewound. 0.4 s used, 0.6 s left.
    (void)play(engine, 28800 + 19200,
               {{0, Command::make_note_on(60, 1.0f)}, {28800, Command::make_note_off(60)}});
    const std::int64_t now = engine.sample_time();
    CHECK(pool.key_tape_left(60, now) == 48000 - 19200);
    CHECK(pool.key_tape_left(61, now) == 48000); // another key's tape is whole
    const AudioBuffer out = play(engine, 40000, {{0, Command::make_note_on(60, 1.0f)}});
    const std::size_t end = silent_from(out.channels[0]);
    CHECK(end <= 28800);
    CHECK(end > 28800 - 48);
    CHECK(pool.tape_ends() == 1);

    // Up long enough, the tape is whole again (and never more than whole).
    (void)play(engine, 3 * 48000, {{0, Command::make_note_off(60)}});
    CHECK(pool.key_tape_left(60, engine.sample_time()) == 48000);

    // Held past its end, the tape is used up; struck again at once, the key
    // does not sound. Half a second later it has 0.25 s.
    const AudioBuffer used = play(engine, 60000, {{0, Command::make_note_on(60, 1.0f)},
                                                  {59000, Command::make_note_off(60)},
                                                  {59000, Command::make_note_on(60, 1.0f)}});
    CHECK(pool.active_voices() == 0);
    CHECK(silent_from(std::span<const float>(used.channels[0]).subspan(48000)) == 0);
    (void)play(engine, 24000, {{0, Command::make_note_off(60)}});
    CHECK(pool.key_tape_left(60, engine.sample_time()) == 12000);

    // Rewind 0: the tape is back at once, every note gets all of it.
    z.tape = tape_of(1.0, 0.0);
    publish(engine, z);
    (void)play(engine, 48000 + 100, {{0, Command::make_note_on(62, 1.0f)}, {48000 + 50, Command::make_note_off(62)}});
    const AudioBuffer again = play(engine, 60000, {{0, Command::make_note_on(62, 1.0f)}});
    const std::size_t end_again = silent_from(again.channels[0]);
    CHECK(end_again <= 48000);
    CHECK(end_again > 48000 - 48);
}

TEST_CASE("tape-left events count down in each voice's voice_position events", "[tape][playhead]")
{
    Engine engine(pun::test::manual_pitch_cache({}, 0));
    engine.prepare(rate48, 128);
    Zone z{looping_sine(), tape_of(1.0)};
    z.loop = whole_periods();
    publish(engine, z);
    std::vector<Event> events;
    // Note 60 at 1000 (1 s of tape); note 62 at 12000, with the tape turned
    // off before it: no tape.
    (void)play(engine, 12000, {{1000, Command::make_note_on(60, 1.0f)}}, 1, BlockSizes::fixed(128), &events);
    z.tape.on = false;
    publish(engine, z);
    (void)play(engine, 60000, {{0, Command::make_note_on(62, 1.0f)}}, 1, BlockSizes::fixed(128), &events);
    const auto positions = positions_of(events);
    std::size_t checked = 0;
    int last_ms = 100000;
    for (const Event& e : positions) {
        const VoicePositionEvent& p = e.payload.voice_position;
        if (p.count == 0) {
            continue;
        }
        INFO("at " << e.sample_time << ", note " << static_cast<int>(p.note));
        if (p.note == 62) {
            CHECK(p.tape_left_ms == VoicePositionEvent::no_tape);
            continue;
        }
        const double expected = 1000.0 - static_cast<double>(e.sample_time - 1000) / 48.0;
        CHECK(std::fabs(static_cast<double>(p.tape_left_ms) - expected) <= 0.5);
        CHECK(static_cast<int>(p.tape_left_ms) < last_ms);
        last_ms = p.tape_left_ms;
        ++checked;
    }
    CHECK(checked >= 98); // 1 s of rounds at 100 Hz
    CHECK(last_ms <= 10);
    CHECK(engine.voices().active_voices() == 1); // note 62 still sounds
}

TEST_CASE("64 voices on tape, live ones included, running out and rewinding, run under the audio-thread guard",
          "[tape][realtime][rt-guard]")
{
    ViolationLog log;
    EngineConfig config = pun::test::manual_pitch_cache({}, 0);
    config.violation_handler = &ViolationLog::record;
    config.violation_context = &log;
    Engine engine(config);
    engine.prepare(rate48, 128);
    const auto sound = Sample::make_stereo(44100.0, pun::test::sine_wave(440.0, 44100.0, 22050, 0.02),
                                           pun::test::sine_wave(445.0, 44100.0, 22050, 0.02));
    Zone z{sound, tape_of(0.05, 0.1)};
    z.loop.on = true;
    z.loop.start = 4000;
    z.loop.end = 12000;
    z.root = 100;
    z.amp = AmpEnvelopeSettings{};
    publish(engine, z);
    std::vector<std::uint8_t> keys;
    for (std::uint8_t k = 40; k < 100; ++k) {
        keys.push_back(k);
    }
    pun::test::fill_pitch_cache(engine, keys);
    std::vector<Event> events;
    for (int round = 0; round < 12; ++round) {
        Script script;
        for (std::uint32_t i = 0; i < 60; ++i) {
            const auto note = static_cast<std::uint8_t>(40 + i);
            script.push_back({static_cast<std::int64_t>(i * 7 % 300), Command::make_note_on(note, 0.5f)});
            script.push_back({static_cast<std::int64_t>(600 + (i * 131 + round * 17) % 3000), Command::make_note_off(note)});
        }
        for (std::uint32_t i = 0; i < 8; ++i) { // un-cached: live
            script.push_back({static_cast<std::int64_t>(100 + i), Command::make_note_on(static_cast<std::uint8_t>(20 + i), 0.5f)});
            script.push_back({static_cast<std::int64_t>(1500 + i * 300), Command::make_note_off(static_cast<std::uint8_t>(20 + i))});
        }
        (void)play(engine, 4000, script, 2, BlockSizes::random(1, 128, 11 + round), &events);
        z.tape.length_seconds = 0.03 + 0.01 * (round % 4);
        publish(engine, z);
    }
    CHECK(engine.voices().tape_ends() > 100);
    CHECK(log.total() == 0);
}
