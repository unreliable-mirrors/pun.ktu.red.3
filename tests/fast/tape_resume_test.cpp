// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Tape mode RESUME (issue #26, ADR 0050, 0051): each key keeps its own read
// position. Holding the key moves it, releasing rewinds it at the rewind
// speed by retracing the path the voice took (loop wraps, P-P turns), and
// the next strike starts from there, with a short fade-in. RESTART (the
// default) is the tape as built in ADR 0047.

#include "support/offline_render.hpp"
#include "support/platform_hash.hpp"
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
#include <cstring>
#include <memory>
#include <span>
#include <utility>
#include <vector>

using pun::engine::AmpEnvelopeSettings;
using pun::engine::Command;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::KeySource;
using pun::engine::PlayDirection;
using pun::engine::Sample;
using pun::engine::TapeLength;
using pun::engine::TapeMode;
using pun::engine::SoundSlot;
using pun::engine::VoiceInfo;
using pun::engine::ZoneLoop;
using pun::test::AudioBuffer;
using pun::test::BlockSizes;
using pun::test::OfflineRenderOptions;
using pun::test::Script;
using pun::test::ViolationLog;

namespace {

constexpr double rate48 = 48000.0;

AudioBuffer play(Engine& engine, std::int64_t frames, Script script = {}, std::uint32_t channels = 1,
                 BlockSizes blocks = BlockSizes::fixed(128))
{
    for (auto& c : script) {
        c.time += engine.sample_time();
    }
    OfflineRenderOptions options;
    options.channels = channels;
    options.blocks = std::move(blocks);
    options.script = std::move(script);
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

std::uint64_t fnv(std::uint64_t h, std::span<const float> s)
{
    for (const float f : s) {
        std::uint32_t bits = 0;
        std::memcpy(&bits, &f, sizeof bits);
        for (int i = 0; i < 4; ++i) {
            h ^= (bits >> (8 * i)) & 0xFFu;
            h *= 0x100000001b3ull;
        }
    }
    return h;
}

} // namespace

TEST_CASE("RESTART renders bit-identically to the tape as built before tape modes (ADR 0047)", "[tape][resume]")
{
    // Root, cached and live keys, FWD loop, REV and P-P, re-struck while
    // their tapes rewind, at random block sizes, stereo out.
    std::uint64_t h = 0xcbf29ce484222325ull;
    for (const PlayDirection d : {PlayDirection::forward, PlayDirection::reverse, PlayDirection::ping_pong}) {
        Engine engine(pun::test::manual_pitch_cache({}, 12));
        engine.set_master_limit_on(false); // timing / bit-exact MAIN: no limiter delay (issue #51)
        engine.prepare(rate48, 128);
        Zone z{pun::test::sine_sample(220.0, rate48, 1.0, 0.5), tape_of(0.5, 1.0)};
        z.loop.on = true;
        z.loop.start = 12000;
        z.loop.end = 12000 + 14 * 2400;
        z.loop.crossfade_ms = 10.0;
        z.direction = d;
        publish(engine, z);
        pun::test::fill_pitch_cache(engine, {64});
        Script script;
        for (std::int64_t r = 0; r < 4; ++r) {
            const std::int64_t at = r * 20000;
            script.push_back({at, Command::make_note_on(60, 1.0f)});
            script.push_back({at + 300, Command::make_note_on(64, 0.8f)});
            script.push_back({at + 700, Command::make_note_on(66, 0.6f)});
            script.push_back({at + 9000 + r * 1000, Command::make_note_off(60)});
            script.push_back({at + 11000, Command::make_note_off(64)});
            script.push_back({at + 13000 - r * 500, Command::make_note_off(66)});
        }
        const AudioBuffer out = play(engine, 100000, script, 2, BlockSizes::random(1, 512, 3));
        h = fnv(h, out.channels[0]);
        h = fnv(h, out.channels[1]);
    }
    // The hash the code before tape modes (f25363e) renders, in debug and
    // release alike.
    std::printf("RESTART hash: %016llx\n", static_cast<unsigned long long>(h));
    CHECK(h == pun::test::platform_hash(0x8872966218a8077dull, 0x75b30390e1ec39a5ull, 0x1a526fe9452399bdull));
    CHECK(TapeLength{}.mode == TapeMode::restart);
}

namespace {

TapeLength resume_tape(double length, double rewind)
{
    TapeLength t = tape_of(length, rewind);
    t.mode = TapeMode::resume;
    return t;
}

// The newest voice on `note` (its slot), or -1.
int voice_of(const Engine& engine, std::uint8_t note, SoundSlot layer = SoundSlot::a)
{
    const auto& pool = engine.voices();
    int best = -1;
    std::int64_t newest = -1;
    for (std::size_t s = 0; s < pool.voice_count(); ++s) {
        const VoiceInfo i = pool.info(s, layer);
        if (i.stage != pun::engine::AmpEnvelope::Stage::idle && i.note == note && i.start_time > newest) {
            best = static_cast<int>(s);
            newest = i.start_time;
        }
    }
    return best;
}

// A held note's read, block by block: [k] is the voice's position and rate
// at frames_played (k + 1) x 128.
struct Track {
    std::vector<double> position;
    std::vector<double> rate;
};

Track hold(Engine& engine, std::uint8_t note, int blocks, SoundSlot layer = SoundSlot::a)
{
    Track t;
    for (int k = 0; k < blocks; ++k) {
        Script s;
        if (k == 0) {
            s.push_back({0, Command::make_note_on(note, 1.0f)});
        }
        (void)play(engine, 128, s);
        const int slot = voice_of(engine, note, layer);
        const VoiceInfo i = slot >= 0 ? engine.voices().info(static_cast<std::size_t>(slot), layer) : VoiceInfo{};
        t.position.push_back(slot >= 0 ? i.position : std::nan(""));
        t.rate.push_back(i.rate);
    }
    return t;
}

double max_step(std::span<const float> s, std::size_t from, std::size_t to)
{
    double m = 0.0;
    for (std::size_t i = std::max<std::size_t>(from, 1); i < to && i < s.size(); ++i) {
        m = std::max(m, std::fabs(static_cast<double>(s[i]) - static_cast<double>(s[i - 1])));
    }
    return m;
}

ZoneLoop loop_of(std::int64_t start, std::int64_t end)
{
    ZoneLoop l;
    l.on = true;
    l.start = start;
    l.end = end;
    l.crossfade_ms = 10.0;
    return l;
}

} // namespace

TEST_CASE("RESUME, FWD, no loop: held 2 s, up 1 s, the next note starts where the tape rewound to, click-free",
          "[tape][resume][clicks]")
{
    const auto sound = pun::test::sine_sample(220.0, rate48, 10.0, 0.5);
    // Rewind 8 s for an 8 s tape: 1 s of tape back per second up (ADR 0047:
    // the rewind time is the time to rewind a whole tape).
    Engine engine(pun::test::manual_pitch_cache({}, 0));
    engine.prepare(rate48, 128);
    publish(engine, Zone{sound, resume_tape(8.0, 8.0)});
    const auto& pool = engine.voices();
    (void)hold(engine, 60, 750); // 2 s
    (void)play(engine, 48000, {{0, Command::make_note_off(60)}});
    const std::int64_t now = engine.sample_time();
    CHECK(pool.key_tape_left(60, now) == 7 * 48000);
    CHECK(std::fabs(pool.key_position(60, now) - 48000.0) < 1e-6);
    const AudioBuffer out = play(engine, 4800, {{0, Command::make_note_on(60, 1.0f)}});
    const int slot = voice_of(engine, 60);
    REQUIRE(slot >= 0);
    const VoiceInfo v = pool.info(static_cast<std::size_t>(slot));
    CHECK(std::fabs(v.position - (48000.0 + 4800.0)) < 1e-6); // 1.0 s in, + the 0.1 s just played
    CHECK(v.tape_left == 7 * 48000 - 4800);                   // tape left and position in step
    // No click: the 1 ms fade-in steps no more than the steady sound plus
    // A / 48; a hard start would step up to A = 0.5.
    const auto s = std::span<const float>(out.channels[0]);
    const double steady = max_step(s, 1000, 4000);
    const double start = std::max(std::fabs(static_cast<double>(s[0])), max_step(s, 0, 200));
    std::printf("resume FWD: max |step| %.5f at the strike, %.5f steady\n", start, steady);
    CHECK(steady > 0.01);
    CHECK(start < steady + 0.5 / 48.0 + 1e-4);
    CHECK(std::fabs(s[0]) < 0.5 / 48.0 + 1e-6);

    // Rewind 4 s (2 s of tape back per second): after 1 s up the tape is
    // back at the start, and the note plays exactly as a fresh one.
    Engine fast(pun::test::manual_pitch_cache({}, 0));
    fast.prepare(rate48, 128);
    publish(fast, Zone{sound, resume_tape(8.0, 4.0)});
    (void)hold(fast, 60, 750);
    (void)play(fast, 48000, {{0, Command::make_note_off(60)}});
    CHECK(fast.voices().key_position(60, fast.sample_time()) == 0.0);
    const AudioBuffer again = play(fast, 4800, {{0, Command::make_note_on(60, 1.0f)}});
    Engine fresh(pun::test::manual_pitch_cache({}, 0));
    fresh.prepare(rate48, 128);
    publish(fresh, Zone{sound, tape_of(8.0, 4.0)});
    const AudioBuffer restart = play(fresh, 4800, {{0, Command::make_note_on(60, 1.0f)}});
    CHECK(again.channels[0] == restart.channels[0]);
}

TEST_CASE("RESUME with a loop and with P-P: the rewind retraces wraps and turns, for root, cached and live keys",
          "[tape][resume][loop]")
{
    for (const KeySource want : {KeySource::root, KeySource::cached, KeySource::live}) {
        for (const PlayDirection d : {PlayDirection::forward, PlayDirection::reverse, PlayDirection::ping_pong}) {
            INFO("source " << static_cast<int>(want) << ", direction " << static_cast<int>(d));
            Engine engine(pun::test::manual_pitch_cache({}, 12));
            engine.prepare(rate48, 128);
            Zone z{pun::test::sine_sample(220.0, rate48, 1.0, 0.5), resume_tape(8.0, 8.0)};
            z.loop = loop_of(12000, 12000 + 14 * 2400); // 0.7 s
            z.direction = d;
            publish(engine, z);
            const std::uint8_t note = want == KeySource::root ? 60 : want == KeySource::cached ? 64 : 66;
            if (want == KeySource::cached) {
                pun::test::fill_pitch_cache(engine, {64});
            }
            const auto& pool = engine.voices();
            const Track a = hold(engine, note, 750); // 2 s
            REQUIRE(pool.info(static_cast<std::size_t>(voice_of(engine, note))).source == want);
            // The path wrapped (FWD, REV) or turned (P-P) before the frame it
            // rewinds to.
            int changes = 0;
            for (std::size_t k = 1; k < 468; ++k) {
                changes += d == PlayDirection::ping_pong ? (a.rate[k] < 0.0) != (a.rate[k - 1] < 0.0)
                                                         : std::fabs(a.position[k] - a.position[k - 1]) > 1000.0;
            }
            CHECK(changes >= 1);

            // Up 36096 frames at speed 1: back to tape 59904 = 468 blocks.
            (void)play(engine, 36096, {{0, Command::make_note_off(note)}});
            const double lat = want == KeySource::live ? static_cast<double>(pool.shifter_latency()) : 0.0;
            if (want != KeySource::live) {
                CHECK(std::fabs(pool.key_position(note, engine.sample_time()) - a.position[467]) < 2.0);
            }
            // Struck: it goes on from there, the same way, along the same path.
            const Track b = hold(engine, note, 40);
            std::size_t compared = 0;
            for (std::size_t k = 0; k < 40; ++k) {
                if (static_cast<double>((k + 1) * 128) < lat + 128.0) {
                    continue; // a live voice before its sound begins
                }
                INFO("block " << k);
                CHECK(std::fabs(b.position[k] - a.position[468 + k]) < 2.0);
                CHECK((b.rate[k] < 0.0) == (a.rate[468 + k] < 0.0));
                ++compared;
            }
            CHECK(compared >= 30);

            // Up again, longer: back past this note's start, into the first
            // note's path (tape 65024 - 39936 = 25088 = 196 blocks).
            (void)play(engine, 39936, {{0, Command::make_note_off(note)}});
            const Track c = hold(engine, note, 40);
            for (std::size_t k = 0; k < 40; ++k) {
                if (static_cast<double>((k + 1) * 128) < lat + 128.0) {
                    continue;
                }
                INFO("again, block " << k);
                CHECK(std::fabs(c.position[k] - a.position[196 + k]) < 2.0);
                CHECK((c.rate[k] < 0.0) == (a.rate[196 + k] < 0.0));
            }
        }
    }
}

TEST_CASE("RESUME with A/B: one tape per key, each layer retraces its own path", "[tape][resume][ab]")
{
    Engine engine(pun::test::manual_pitch_cache({}, 0));
    engine.prepare(rate48, 128);
    auto s = pun::test::sampler_snapshot(pun::test::sine_sample(220.0, rate48, 1.0, 0.5), 60,
                                         pun::test::instant_envelope());
    s->zone.tape = resume_tape(8.0, 8.0);
    s->zone.tape_b = s->zone.tape; // issue #443: the same tape on B (a set from before)
    s->zone.loop = loop_of(12000, 12000 + 14 * 2400);
    s->zone.b.sample = pun::test::sine_sample(330.0, 44100.0, 10.0, 0.25); // read at 44.1 / 48, no loop
    s->zone.b.root_key = 60;
    s->zone.balance = 0.5f;
    engine.publish(std::move(s));
    const auto& pool = engine.voices();

    // Held 1 s, noting both layers' reads; then up 23936 frames: back to
    // tape 24064 = 188 blocks.
    Track a;
    Track b;
    for (int k = 0; k < 375; ++k) {
        Script sc;
        if (k == 0) {
            sc.push_back({0, Command::make_note_on(60, 1.0f)});
        }
        (void)play(engine, 128, sc);
        const auto slot = static_cast<std::size_t>(voice_of(engine, 60));
        a.position.push_back(pool.info(slot, SoundSlot::a).position);
        b.position.push_back(pool.info(slot, SoundSlot::b).position);
    }
    REQUIRE(pool.info(static_cast<std::size_t>(voice_of(engine, 60)), SoundSlot::b).source == KeySource::root);
    (void)play(engine, 23936, {{0, Command::make_note_off(60)}});
    const std::int64_t now = engine.sample_time();
    CHECK(std::fabs(pool.key_position(60, now, SoundSlot::a) - a.position[187]) < 1e-6);
    CHECK(std::fabs(pool.key_position(60, now, SoundSlot::b) - b.position[187]) < 1e-6);
    CHECK(std::fabs(b.position[187] - 24064.0 * 44100.0 / 48000.0) < 1e-6);
    (void)play(engine, 128, {{0, Command::make_note_on(60, 1.0f)}});
    const auto slot = static_cast<std::size_t>(voice_of(engine, 60));
    CHECK(std::fabs(pool.info(slot, SoundSlot::a).position - a.position[188]) < 1e-6);
    CHECK(std::fabs(pool.info(slot, SoundSlot::b).position - b.position[188]) < 1e-6);
}

TEST_CASE("RESUME: a key whose unlooped sound ran out does not sound until its tape rewinds back into it",
          "[tape][resume]")
{
    Engine engine(pun::test::manual_pitch_cache({}, 0));
    engine.prepare(rate48, 128);
    publish(engine, Zone{pun::test::sine_sample(220.0, rate48, 0.5, 0.5), resume_tape(8.0, 8.0)});
    const auto& pool = engine.voices();
    (void)hold(engine, 60, 375); // 1 s held: the 0.5 s sound ended at 0.5 s
    (void)play(engine, 12032, {{0, Command::make_note_off(60)}}); // back to tape 35968: past the sound
    const AudioBuffer past = play(engine, 4800, {{0, Command::make_note_on(60, 1.0f)}});
    CHECK(pool.active_voices() == 0);
    CHECK(std::all_of(past.channels[0].begin(), past.channels[0].end(), [](float x) { return x == 0.0f; }));
    // The key's tape ran on while held (to 40768) and rewinds again: up
    // 24832 frames, back to tape 15936, inside the sound.
    (void)play(engine, 24832, {{0, Command::make_note_off(60)}});
    CHECK(std::fabs(pool.key_position(60, engine.sample_time()) - 15936.0) < 1e-6);
    (void)play(engine, 128, {{0, Command::make_note_on(60, 1.0f)}});
    CHECK(pool.active_voices() == 1);
    CHECK(std::fabs(pool.info(0).position - (15936.0 + 128.0)) < 1e-6);
}

TEST_CASE("RESUME: 64 voices on tape, live ones included, looping, turning and rewinding, run under the "
          "audio-thread guard",
          "[tape][resume][realtime][rt-guard]")
{
    ViolationLog log;
    EngineConfig config = pun::test::manual_pitch_cache({}, 0);
    config.violation_handler = &ViolationLog::record;
    config.violation_context = &log;
    Engine engine(config);
    engine.prepare(rate48, 128);
    const auto sound = Sample::make_stereo(44100.0, pun::test::sine_wave(440.0, 44100.0, 22050, 0.02),
                                           pun::test::sine_wave(445.0, 44100.0, 22050, 0.02));
    Zone z{sound, resume_tape(0.08, 0.1)};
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
    const PlayDirection directions[] = {PlayDirection::forward, PlayDirection::ping_pong, PlayDirection::reverse};
    for (int round = 0; round < 12; ++round) {
        Script script;
        for (std::uint32_t i = 0; i < 60; ++i) {
            const auto note = static_cast<std::uint8_t>(40 + i);
            script.push_back({static_cast<std::int64_t>(i * 7 % 300), Command::make_note_on(note, 0.5f)});
            script.push_back(
                {static_cast<std::int64_t>(600 + (i * 131 + round * 17) % 3000), Command::make_note_off(note)});
        }
        for (std::uint32_t i = 0; i < 8; ++i) { // un-cached: live
            const auto note = static_cast<std::uint8_t>(20 + i);
            script.push_back({static_cast<std::int64_t>(100 + i), Command::make_note_on(note, 0.5f)});
            script.push_back({static_cast<std::int64_t>(1500 + i * 300), Command::make_note_off(note)});
        }
        (void)play(engine, 4000, script, 2, BlockSizes::random(1, 128, 11 + round));
        z.direction = directions[round % 3];
        z.loop.end = 12000 + 500 * (round % 4); // a moved loop: new segments
        publish(engine, z);
    }
    CHECK(engine.voices().tape_ends() > 50);
    CHECK(log.total() == 0);
}
