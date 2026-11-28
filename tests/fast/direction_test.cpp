// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Playback direction (issue #16, ADR 0010, 0042): FWD / REV per zone. A
// reversed note starts at the sound's last frame and reads towards the
// first, for root, cached and live keys (cached copies are read backwards:
// no second cache). Changing the direction while notes sound turns them
// around where they are, with a ~5 ms crossfade. Sounding voices report
// where they read as voice_position events, at a fixed rate.

#include "support/offline_render.hpp"
#include "support/realtime_stress.hpp"
#include "support/signal_analysis.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/amp_envelope.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/pitch_cache.hpp>
#include <pun/engine/pitch_shifter.hpp>
#include <pun/engine/project_snapshot.hpp>
#include <pun/engine/resampler.hpp>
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
using pun::engine::ResamplerKind;
using pun::engine::Sample;
using pun::test::AudioBuffer;
using pun::test::BlockSizes;
using pun::test::OfflineRenderOptions;
using pun::test::Script;
using pun::test::ViolationLog;

namespace {

constexpr double rate48 = 48000.0;

AudioBuffer play(Engine& engine, std::int64_t frames, Script script, std::uint32_t channels = 1,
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

void append(AudioBuffer& to, const AudioBuffer& more)
{
    for (std::size_t c = 0; c < to.channels.size(); ++c) {
        to.channels[c].insert(to.channels[c].end(), more.channels[c].begin(), more.channels[c].end());
    }
}

struct Zone {
    std::shared_ptr<const Sample> sample;
    std::uint8_t root = 60;
    AmpEnvelopeSettings amp = pun::test::instant_envelope();
    ResamplerKind resampler = ResamplerKind::sinc;
    bool may_play_uncached = true;
};

void publish(Engine& engine, const Zone& z, PlayDirection direction)
{
    auto s = pun::test::sampler_snapshot(z.sample, z.root, z.amp);
    s->zone.resampler = z.resampler;
    s->zone.may_play_uncached = z.may_play_uncached;
    s->zone.direction = direction;
    engine.publish(std::move(s));
}

std::shared_ptr<const Sample> reversed(const Sample& s)
{
    std::vector<float> ch[2];
    for (std::uint32_t c = 0; c < s.channel_count(); ++c) {
        ch[c].assign(s.channel(c), s.channel(c) + s.frames());
        std::reverse(ch[c].begin(), ch[c].end());
    }
    return s.channel_count() == 2 ? Sample::make_stereo(s.sample_rate(), ch[0], ch[1])
                                  : Sample::make_mono(s.sample_rate(), ch[0]);
}

// A decaying, slightly inharmonic tone with an instant attack at `hit`: a
// sound whose direction is audible (and whose transient a pitch shifter
// smears).
std::vector<float> pluck(std::size_t frames, std::size_t hit, double seconds_decay = 0.08)
{
    std::vector<float> v(frames, 0.0f);
    for (std::size_t i = hit; i < frames; ++i) {
        const double t = static_cast<double>(i - hit) / rate48;
        const double env = std::exp(-t / seconds_decay);
        v[i] = static_cast<float>(0.5 * env *
                                  (std::sin(2.0 * 3.141592653589793 * 220.0 * t) +
                                   0.5 * std::sin(2.0 * 3.141592653589793 * 573.0 * t) +
                                   0.3 * std::sin(2.0 * 3.141592653589793 * 1411.0 * t)));
    }
    return v;
}

// Largest |second difference| in s[from, to): a high-pass that a click
// (a step or a kink) stands out in.
double max_second_difference(std::span<const float> s, std::size_t from, std::size_t to)
{
    double m = 0.0;
    for (std::size_t i = std::max<std::size_t>(from, 1); i + 1 < std::min(to, s.size()); ++i) {
        const double d = static_cast<double>(s[i + 1]) - 2.0 * s[i] + s[i - 1];
        m = std::max(m, std::fabs(d));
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

TEST_CASE("REV on the root key is bit-exact against the reversed buffer played forward", "[direction][root]")
{
    for (const ResamplerKind kind : {ResamplerKind::sinc, ResamplerKind::linear}) {
        for (const bool stereo : {false, true}) {
            for (const bool to_end : {false, true}) {
                INFO((kind == ResamplerKind::sinc ? "sinc" : "linear") << (stereo ? " stereo" : " mono")
                                                                        << (to_end ? ", to the end" : ", released"));
                const auto wave = pluck(12000, 300);
                const auto sound = stereo ? Sample::make_stereo(rate48, wave, pun::test::sine_wave(331.0, rate48, 12000, 0.4))
                                          : Sample::make_mono(rate48, wave);
                const AmpEnvelopeSettings amp; // defaults: 2 ms attack, 200 ms release
                auto render = [&](std::shared_ptr<const Sample> sample, PlayDirection direction) {
                    Engine engine(pun::test::manual_pitch_cache({}, 0));
                    engine.prepare(rate48, 128);
                    publish(engine, Zone{std::move(sample), 60, amp, kind}, direction);
                    Script script = {{100, Command::make_note_on(60, 0.8f)}};
                    if (!to_end) {
                        script.push_back({7000, Command::make_note_off(60)});
                    }
                    return play(engine, 14000, script, 2, BlockSizes::random(1, 128, 7));
                };
                const AudioBuffer rev = render(sound, PlayDirection::reverse);
                const AudioBuffer fwd = render(reversed(*sound), PlayDirection::forward);
                CHECK(rev.channels == fwd.channels);
                CHECK(pun::test::rms(rev.channels[0]) > 0.01);
                // It is the sound backwards: loudest at the end (the hit).
                const auto s = std::span<const float>(rev.channels[0]);
                if (to_end) {
                    CHECK(pun::test::rms(s.subspan(100 + 11000, 600)) > 4.0 * pun::test::rms(s.subspan(100 + 2000, 600)));
                }
            }
        }
    }
}

TEST_CASE("REV on a cached key reads the cached copy backwards, bit-exactly", "[direction][cache]")
{
    for (const bool stereo : {false, true}) {
        INFO((stereo ? "stereo" : "mono"));
        const auto sound = stereo ? Sample::make_stereo(rate48, pluck(20000, 500), pun::test::sine_wave(450.0, rate48, 20000, 0.5))
                                  : Sample::make_mono(rate48, pluck(20000, 500));
        Engine engine(pun::test::manual_pitch_cache({}, 0));
        engine.set_master_limit_on(false); // timing / bit-exact MAIN: no limiter delay (issue #51)
        engine.prepare(rate48, 128);
        publish(engine, Zone{sound}, PlayDirection::reverse);
        pun::test::fill_pitch_cache(engine, {67});
        const auto copy = engine.pitch_cache().copy(67);
        REQUIRE(copy != nullptr);

        constexpr std::int64_t on = 1000;
        AudioBuffer out = play(engine, 2000, {{on, Command::make_note_on(67, 1.0f)}}, 2, BlockSizes::random(1, 128, 3));
        CHECK(engine.voices().info(0).source == KeySource::cached);
        CHECK(engine.voices().info(0).rate < 0.0);
        append(out, play(engine, 22000, {}, 2, BlockSizes::random(1, 128, 4)));
        const auto n = static_cast<std::size_t>(copy->frames());
        for (std::uint32_t c = 0; c < 2; ++c) {
            const auto s = std::span<const float>(out.channels[c]);
            CHECK(pun::test::all_zero(s.subspan(0, on)));
            // Every frame up to the ~1 ms fade at the (reversed) end is the
            // copy's, last frame first.
            const std::size_t plain = n - engine.voices().declick_frames();
            std::size_t mismatches = 0;
            for (std::size_t i = 0; i < plain; ++i) {
                mismatches += s[on + i] != copy->channel(c)[n - 1 - i] ? 1u : 0u;
            }
            CHECK(mismatches == 0);
            CHECK(pun::test::all_zero(s.subspan(on + n)));
        }
    }
}

TEST_CASE("REV on a live key feeds the shifter backwards: the reversed sound at the key's pitch",
          "[direction][live]")
{
    // A sine that swells from silence: forward it gets louder, reversed it
    // fades out. Live, at +7 semitones.
    const std::size_t frames = 48000;
    std::vector<float> swell(frames);
    for (std::size_t i = 0; i < frames; ++i) {
        swell[i] = static_cast<float>(0.5 * (static_cast<double>(i) / frames) *
                                      std::sin(2.0 * 3.141592653589793 * 300.0 * static_cast<double>(i) / rate48));
    }
    const auto sound = Sample::make_mono(rate48, swell);
    for (const PlayDirection dir : {PlayDirection::forward, PlayDirection::reverse}) {
        const bool rev = dir == PlayDirection::reverse;
        INFO((rev ? "reverse" : "forward"));
        Engine engine(pun::test::manual_pitch_cache({}, 0));
        engine.prepare(rate48, 128);
        publish(engine, Zone{sound}, dir);
        const AudioBuffer out = play(engine, 52000, {{0, Command::make_note_on(67, 1.0f)}});
        CHECK(engine.voices().info(0).stage == pun::engine::AmpEnvelope::Stage::idle); // played to its end
        const auto s = std::span<const float>(out.channels[0]);
        const double early = pun::test::rms(s.subspan(5000, 4800));
        const double late = pun::test::rms(s.subspan(40000, 4800));
        CHECK((rev ? early > 3.0 * late : late > 3.0 * early));
        const double f = pun::test::estimate_frequency(s.subspan(rev ? 4000 : 30000, 12000), rate48);
        CHECK(std::fabs(pun::test::cents_between(f, 300.0 * std::exp2(7.0 / 12.0))) < 5.0);
    }
}

TEST_CASE("a direction change mid-note continues from the current position, without a click",
          "[direction][turn][clicks]")
{
    // A 220 Hz sine, turned at different phases. The second difference (a
    // high-pass) around the turn stays at the level of the steady sine; a
    // hard turn (the slope flipping in one frame) would be ~2 A w = 70x it.
    const auto sound = pun::test::sine_sample(220.0, rate48, 1.0, 0.5);
    for (const std::int64_t turn_at : {12000, 12011, 12027, 12055, 12081}) {
        for (const ResamplerKind kind : {ResamplerKind::sinc, ResamplerKind::linear}) {
            INFO("turned at " << turn_at << (kind == ResamplerKind::sinc ? ", sinc" : ", linear"));
            Engine engine(pun::test::manual_pitch_cache({}, 0));
            engine.set_master_limit_on(false); // timing / bit-exact MAIN: no limiter delay (issue #51)
            engine.prepare(rate48, 128);
            const Zone zone{sound, 60, pun::test::instant_envelope(), kind};
            publish(engine, zone, PlayDirection::forward);
            constexpr std::int64_t on = 100;
            AudioBuffer out = play(engine, turn_at, {{on, Command::make_note_on(60, 1.0f)}});
            const double before = engine.voices().info(0).position;
            CHECK(before == static_cast<double>(turn_at - on));
            publish(engine, zone, PlayDirection::reverse);
            append(out, play(engine, 1, {}));
            CHECK(engine.voices().info(0).turning);
            CHECK(engine.voices().info(0).rate == -1.0);
            CHECK(engine.voices().info(0).position == before - 1.0); // from where it was, backwards
            append(out, play(engine, 6000, {}));

            const auto s = std::span<const float>(out.channels[0]);
            const auto t = static_cast<std::size_t>(turn_at);
            const std::size_t fade = engine.voices().turn_frames();
            const double steady = max_second_difference(s, 2000, 10000);
            const double turn = max_second_difference(s, t - 8, t + fade + 8);
            std::printf("turn at %lld (%s): max |2nd difference| %.6f around the turn, %.6f steady (%.2fx)\n",
                        static_cast<long long>(turn_at), kind == ResamplerKind::sinc ? "sinc" : "linear", turn, steady,
                        turn / steady);
            CHECK(turn < 2.5 * steady);
            // After the crossfade it is the sound read backwards from the turn.
            std::size_t mismatches = 0;
            for (std::size_t i = fade; i < 5000; ++i) {
                const auto p = static_cast<std::int64_t>(before) - static_cast<std::int64_t>(i);
                mismatches += s[t + i] != sound->channel(0)[p] ? 1u : 0u;
            }
            CHECK(mismatches == 0);
        }
    }
}

TEST_CASE("turning back within a crossfade, and turning near the sound's ends, stay click-free",
          "[direction][turn][clicks]")
{
    const auto sound = pun::test::sine_sample(220.0, rate48, 0.5, 0.5);
    const Zone zone{sound};
    SECTION("back and forth every 100 frames")
    {
        Engine engine(pun::test::manual_pitch_cache({}, 0));
        engine.prepare(rate48, 128);
        publish(engine, zone, PlayDirection::forward);
        AudioBuffer out = play(engine, 8000, {{0, Command::make_note_on(60, 1.0f)}});
        PlayDirection dir = PlayDirection::forward;
        for (int i = 0; i < 20; ++i) {
            dir = dir == PlayDirection::forward ? PlayDirection::reverse : PlayDirection::forward;
            publish(engine, zone, dir);
            append(out, play(engine, 100, {}));
        }
        append(out, play(engine, 2000, {}));
        const auto s = std::span<const float>(out.channels[0]);
        const double steady = max_second_difference(s, 1000, 7000);
        const double turns = max_second_difference(s, 7990, 10100);
        std::printf("20 turns 100 frames apart: max |2nd difference| %.6f, steady %.6f (%.2fx)\n", turns, steady,
                    turns / steady);
        CHECK(turns < 2.5 * steady);
        CHECK(pun::test::rms(s.subspan(8000, 2000)) > 0.2); // still sounding
    }
    SECTION("turned near the sound's ends: the read that runs out fades with the usual 1 ms end fade")
    {
        // Near an end the old or the new direction's read runs out during
        // the crossfade and takes the voice's ~1 ms end fade (a gain ramp,
        // not a step): judged by the first difference, where a step shows.
        Engine engine(pun::test::manual_pitch_cache({}, 0));
        engine.prepare(rate48, 128);
        publish(engine, zone, PlayDirection::forward);
        AudioBuffer out = play(engine, 3000, {{0, Command::make_note_on(60, 1.0f)}});
        publish(engine, zone, PlayDirection::reverse); // at position 3000
        append(out, play(engine, 2980, {}));           // now 20 frames from frame 0
        publish(engine, zone, PlayDirection::forward); // the old read runs out of the sound
        append(out, play(engine, 3000, {}));
        publish(engine, zone, PlayDirection::reverse);
        append(out, play(engine, 3200, {})); // reaches frame 0 at ~12000 and ends
        CHECK(engine.voices().active_voices() == 0);
        // A new note, forward, turned 20 frames in: the new direction runs
        // out during the crossfade; the voice ends with it.
        publish(engine, zone, PlayDirection::forward);
        append(out, play(engine, 20, {{0, Command::make_note_on(60, 1.0f)}}));
        publish(engine, zone, PlayDirection::reverse);
        append(out, play(engine, 1000, {}));
        CHECK(engine.voices().active_voices() == 0);
        const auto s = std::span<const float>(out.channels[0]);
        double steady = 0.0;
        double worst = 0.0;
        for (std::size_t i = 1; i < s.size(); ++i) {
            const double d = std::fabs(static_cast<double>(s[i]) - s[i - 1]);
            (i < 2900 ? steady : worst) = std::max(i < 2900 ? steady : worst, d);
        }
        std::printf("turns near the ends: max |1st difference| %.5f, steady %.5f (%.2fx)\n", worst, steady,
                    worst / steady);
        CHECK(worst < 1.6 * steady);
    }
}

TEST_CASE("cached and live keys turn around too; a live turn is heard after the shifter's lead",
          "[direction][turn][live][cache]")
{
    const auto sound = pun::test::sine_sample(220.0, rate48, 1.0, 0.5);
    const Zone zone{sound};
    for (const bool cached : {true, false}) {
        INFO((cached ? "cached" : "live"));
        Engine engine(pun::test::manual_pitch_cache({}, 0));
        engine.prepare(rate48, 128);
        publish(engine, zone, PlayDirection::forward);
        if (cached) {
            pun::test::fill_pitch_cache(engine, {64});
        }
        std::vector<Event> events;
        AudioBuffer out = play(engine, 12000, {{0, Command::make_note_on(64, 1.0f)}}, 1, BlockSizes::fixed(128), &events);
        CHECK(engine.voices().info(0).source == (cached ? KeySource::cached : KeySource::live));
        publish(engine, zone, PlayDirection::reverse);
        append(out, play(engine, 8000, {}, 1, BlockSizes::fixed(128), &events));
        const auto s = std::span<const float>(out.channels[0]);
        const double steady = max_second_difference(s, 4000, 11000);
        const double turn = max_second_difference(s, 11000, 20000);
        std::printf("%s key turned: max |2nd difference| %.6f after the turn, %.6f steady (%.2fx)\n",
                    cached ? "cached" : "live", turn, steady, turn / steady);
        CHECK(turn < 2.5 * steady);
        CHECK(pun::test::rms(s.subspan(14000, 4000)) > 0.25); // the level holds

        // The reported position turns where it was and runs backwards.
        const auto positions = positions_of(events);
        REQUIRE(positions.size() > 20);
        double peak = -1e9;
        std::int64_t peak_time = 0;
        for (const Event& e : positions) {
            if (e.payload.voice_position.count == 1 && e.payload.voice_position.position > peak) {
                peak = e.payload.voice_position.position;
                peak_time = e.sample_time;
            }
        }
        const std::int64_t lead = cached ? 0 : engine.voices().turn_lead();
        // Turned at 12000: a plain voice at once, a live one when its next
        // chunk of input (from 12000 rounded up to 32 frames) is heard.
        const std::int64_t heard = cached ? 12000 : 12000 + lead;
        CHECK(peak_time >= heard - 480);
        CHECK(peak_time <= heard + 480 + 32);
        const Event& last = positions.back();
        CHECK(last.payload.voice_position.reverse);
        CHECK(last.payload.voice_position.position < peak - 3000.0);
    }
}

TEST_CASE("playhead events match the voice's read position, at a fixed rate", "[direction][playhead]")
{
    // 44.1 kHz sound in a 48 kHz engine: the position advances 0.91875
    // frames per output frame.
    const auto sound = pun::test::sine_sample(220.0, 44100.0, 1.0, 0.5);
    const Zone zone{sound};
    const double rate = 44100.0 / rate48;
    const double last = static_cast<double>(sound->frames() - 1);
    Engine engine(pun::test::manual_pitch_cache({}, 0));
    engine.prepare(rate48, 128);
    const auto latency = static_cast<double>(engine.voices().shifter_latency());
    publish(engine, zone, PlayDirection::forward);
    std::vector<Event> events;
    // Root forward at 1000; at 20000 turn to reverse, and a live key (+5)
    // starts reversed at 20000 too.
    (void)play(engine, 20000, {{1000, Command::make_note_on(60, 1.0f)}}, 1, BlockSizes::fixed(128), &events);
    publish(engine, zone, PlayDirection::reverse);
    (void)play(engine, 50000, {{0, Command::make_note_on(65, 1.0f)}}, 1, BlockSizes::fixed(128), &events);

    const auto positions = positions_of(events);
    REQUIRE(!positions.empty());
    // Rounds every 480 frames (100 Hz), at the first block start at or after
    // each multiple of 480: 64 rounds a second, at most a block late.
    std::int64_t previous = -1;
    std::size_t rounds = 0;
    std::size_t checked = 0;
    for (std::size_t i = 0; i < positions.size(); ++i) {
        const Event& e = positions[i];
        const auto& p = e.payload.voice_position;
        INFO("event " << i << " at " << e.sample_time);
        if (p.index == 0) {
            if (previous >= 0) {
                CHECK(e.sample_time / 480 > previous / 480); // one round per 480 frames
                CHECK(e.sample_time - (e.sample_time / 480) * 480 < 128);
            }
            previous = e.sample_time;
            ++rounds;
        }
        if (p.count == 0) {
            continue;
        }
        CHECK(p.index < p.count);
        // The read position, from the note on and the rate.
        if (p.note == 60) {
            const auto t = static_cast<double>(e.sample_time - 1000);
            if (e.sample_time < 20000) {
                CHECK(!p.reverse);
                CHECK(std::fabs(p.position - t * rate) < 1e-6);
            } else {
                CHECK(p.reverse);
                const double turned = 19000.0 * rate; // where the turn happened
                CHECK(std::fabs(p.position - (turned - static_cast<double>(e.sample_time - 20000) * rate)) < 1e-6);
            }
            ++checked;
        } else {
            CHECK(p.note == 65);
            CHECK(p.reverse);
            const auto t = static_cast<double>(e.sample_time - 20000);
            CHECK(std::fabs(p.position - (last - (t - latency) * rate)) < 1e-6);
            ++checked;
        }
    }
    CHECK(checked > 100);
    CHECK(rounds >= 130);
    // Both notes end before the render does: the last event says no voices.
    CHECK(positions.back().payload.voice_position.count == 0);
    CHECK(engine.voices().active_voices() == 0);
    CHECK(engine.dropped_events() == 0);
}

TEST_CASE("voice positions can be turned off", "[direction][playhead]")
{
    EngineConfig config = pun::test::manual_pitch_cache({}, 0);
    config.voice_position_hz = 0.0;
    Engine engine(config);
    engine.prepare(rate48, 128);
    publish(engine, Zone{pun::test::sine_sample(220.0, rate48, 0.2, 0.5)}, PlayDirection::forward);
    std::vector<Event> events;
    (void)play(engine, 12000, {{0, Command::make_note_on(60, 1.0f)}}, 1, BlockSizes::fixed(128), &events);
    CHECK(positions_of(events).empty());
}

TEST_CASE("turns are bit-identical for any block sizes", "[direction][determinism]")
{
    const auto sound = Sample::make_stereo(44100.0, pun::test::sine_wave(220.0, 44100.0, 30000, 0.4),
                                           pun::test::sine_wave(330.0, 44100.0, 30000, 0.4));
    auto render = [&](BlockSizes blocks) {
        Engine engine(pun::test::manual_pitch_cache({}, 0));
        engine.prepare(rate48, 512);
        const Zone zone{sound, 60, AmpEnvelopeSettings{}};
        publish(engine, zone, PlayDirection::forward);
        pun::test::fill_pitch_cache(engine, {64});
        AudioBuffer out = play(engine, 6000,
                               {{10, Command::make_note_on(64, 0.9f)}, // cached
                                {333, Command::make_note_on(55, 0.7f)}, // live
                                {1000, Command::make_note_on(60, 0.5f)}},
                               2, blocks);
        // Turns land on block starts, so render to the same frames each time.
        publish(engine, zone, PlayDirection::reverse);
        append(out, play(engine, 3000, {}, 2, blocks));
        publish(engine, zone, PlayDirection::forward);
        append(out, play(engine, 100, {}, 2, blocks));
        publish(engine, zone, PlayDirection::reverse);
        append(out, play(engine, 20000, {}, 2, blocks));
        return out;
    };
    const AudioBuffer a = render(BlockSizes::fixed(512));
    const AudioBuffer b = render(BlockSizes::random(1, 512, 77));
    const AudioBuffer c = render(BlockSizes::fixed(1));
    CHECK(a.channels == b.channels);
    CHECK(a.channels == c.channels);
    CHECK(pun::test::rms(a.channels[0]) > 0.05);
}

TEST_CASE("64 voices turning back and forth, live ones included, run under the audio-thread guard",
          "[direction][realtime][rt-guard]")
{
    ViolationLog log;
    EngineConfig config = pun::test::manual_pitch_cache({}, 0);
    config.violation_handler = &ViolationLog::record;
    config.violation_context = &log;
    Engine engine(config);
    engine.prepare(rate48, 128);
    const auto sound = Sample::make_stereo(44100.0, pun::test::sine_wave(440.0, 44100.0, 22050, 0.02),
                                           pun::test::sine_wave(445.0, 44100.0, 22050, 0.02));
    const Zone zone{sound, 100, AmpEnvelopeSettings{}};
    publish(engine, zone, PlayDirection::forward);
    std::vector<std::uint8_t> keys;
    for (std::uint8_t k = 40; k < 100; ++k) {
        keys.push_back(k);
    }
    pun::test::fill_pitch_cache(engine, keys);
    Script script;
    for (std::uint32_t i = 0; i < 60; ++i) {
        script.push_back({static_cast<std::int64_t>(i), Command::make_note_on(static_cast<std::uint8_t>(40 + i), 0.5f)});
    }
    for (std::uint32_t i = 0; i < 8; ++i) { // un-cached: live
        script.push_back({static_cast<std::int64_t>(100 + i), Command::make_note_on(static_cast<std::uint8_t>(20 + i), 0.5f)});
    }
    std::vector<Event> events;
    (void)play(engine, 1000, script, 2, BlockSizes::random(1, 128, 5), &events);
    PlayDirection dir = PlayDirection::forward;
    for (int i = 0; i < 30; ++i) {
        dir = dir == PlayDirection::forward ? PlayDirection::reverse : PlayDirection::forward;
        publish(engine, zone, dir);
        (void)play(engine, 300 + (i % 4) * 97, {}, 2, BlockSizes::random(1, 128, 6 + i), &events);
    }
    CHECK(engine.voices().active_voices() == 64);
    CHECK(engine.voices().live_shifters_in_use() > 0);
    CHECK(!positions_of(events).empty());
    CHECK(log.total() == 0);
}

TEST_CASE("reading forward copies backwards vs caching the reversed sound (ADR 0042)", "[direction][cache][measure]")
{
    // Option (b), what is built: a cached copy is PV(x), played reversed as
    // reverse(PV(x)). Option (a) would cache PV(reverse(x)). They differ only
    // in how the phase vocoder treats the transient: compare their short-time
    // envelopes (10 ms RMS) where the sound is loud, and the energy each
    // smears into the silence on the far side of the reversed hit.
    const std::size_t frames = 24000;
    const std::size_t hit = 6000;
    const auto x = Sample::make_mono(rate48, pluck(frames, hit));
    const auto rx = reversed(*x);
    constexpr std::size_t win = 480; // 10 ms: longer than a period of the lowest partial at -12 ST
    // Mean and worst |dB| between two signals' 10 ms envelopes, over the
    // windows within 20 dB of `peak`.
    std::size_t worst_at = 0;
    const auto envelope_difference = [&](std::span<const float> p, std::span<const float> q, double peak) {
        double worst = 0.0;
        double sum = 0.0;
        std::size_t loud = 0;
        for (std::size_t i = 0; i + win <= frames; i += win) {
            const double ep = pun::test::rms(p.subspan(i, win));
            const double eq = pun::test::rms(q.subspan(i, win));
            if (ep < peak * 0.1 && eq < peak * 0.1) {
                continue;
            }
            const double d = std::fabs(20.0 * std::log10(std::max(ep, 1e-9) / std::max(eq, 1e-9)));
            if (d > worst) {
                worst = d;
                worst_at = i;
            }
            sum += d;
            ++loud;
        }
        return std::pair{sum / static_cast<double>(std::max<std::size_t>(loud, 1)), worst};
    };
    for (const double semitones : {7.0, -12.0, 12.0}) {
        const auto pv = pun::engine::render_pitch_shifted(*x, semitones);
        REQUIRE(pv->frames() == static_cast<std::int64_t>(frames));
        const auto b = reversed(*pv);                                    // (b): read backwards
        const auto a = pun::engine::render_pitch_shifted(*rx, semitones); // (a): cached reversed
        const auto sa = std::span<const float>(a->channel(0), frames);
        const auto sb = std::span<const float>(b->channel(0), frames);
        double peak = 0.0;
        for (std::size_t i = 0; i + win <= frames; i += win) {
            peak = std::max(peak, pun::test::rms(sa.subspan(i, win)));
        }
        const auto [mean_ab, worst_ab] = envelope_difference(sa, sb, peak);
        // The original's silence before the hit is, reversed, after the last
        // frame of the hit: frames - hit .. frames. Skip 5 ms at the hit.
        const std::size_t after = frames - hit + 240;
        const auto smear = [&](std::span<const float> s) {
            return 20.0 * std::log10(std::max(pun::test::rms(s.subspan(after, frames - after)), 1e-9) / peak);
        };
        const double level_db = 20.0 * std::log10(pun::test::rms(sa) / pun::test::rms(sb));
        std::printf("%+.0f ST: envelopes (10 ms, within 20 dB of peak) of (a) and (b) differ by %.2f dB mean, "
                    "%.2f dB worst (%.1f ms from the reversed hit); smear past the reversed hit: (b) %.1f dB, "
                    "(a) %.1f dB re peak; overall level %.2f dB apart\n",
                    semitones, mean_ab, worst_ab, (static_cast<double>(worst_at) - static_cast<double>(frames - hit)) / 48.0, smear(sb), smear(sa), level_db);
        CHECK(std::fabs(level_db) < 1.0);
        CHECK(mean_ab < 1.5);
    }
}
