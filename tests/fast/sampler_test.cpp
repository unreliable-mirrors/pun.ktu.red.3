// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Voice pool and repitching sampler (issue #4, ADR 0006).

#include "support/offline_render.hpp"
#include "support/realtime_stress.hpp"
#include "support/signal_analysis.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/amp_envelope.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/resampler.hpp>
#include <pun/engine/sample.hpp>
#include <pun/engine/voice_pool.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <random>
#include <span>
#include <stdexcept>
#include <thread>
#include <vector>

using pun::engine::AmpEnvelope;
using pun::engine::AmpEnvelopeSettings;
using pun::engine::Command;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::Event;
using pun::engine::EventType;
using pun::engine::KeySource;
using pun::engine::LinearResampler;
using pun::engine::Sample;
using pun::engine::VoiceInfo;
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
    OfflineRenderOptions options;
    options.channels = channels;
    options.blocks = std::move(blocks);
    options.script = std::move(script);
    options.events = events;
    return pun::test::render_offline(engine, frames, options);
}

double max_step(std::span<const float> s, std::size_t from, std::size_t to)
{
    double m = 0.0;
    for (std::size_t i = std::max<std::size_t>(from, 1); i < to && i < s.size(); ++i) {
        m = std::max(m, std::fabs(static_cast<double>(s[i]) - static_cast<double>(s[i - 1])));
    }
    return m;
}

std::int64_t first_nonzero(std::span<const float> v)
{
    for (std::size_t i = 0; i < v.size(); ++i) {
        if (v[i] != 0.0f) {
            return static_cast<std::int64_t>(i);
        }
    }
    return -1;
}

std::vector<Event> voice_count_events(const std::vector<Event>& events)
{
    std::vector<Event> out;
    for (const Event& e : events) {
        if (e.type == EventType::voice_count) {
            out.push_back(e);
        }
    }
    return out;
}

// A sample whose destruction (thread and whether it was the audio thread)
// is recorded through the shared_ptr deleter.
struct SampleLifetime {
    std::atomic<bool> destroyed{false};
    std::atomic<bool> on_audio_thread{false};
    std::thread::id thread;
};

std::shared_ptr<const Sample> tracked_dc_sample(float value, std::size_t frames, SampleLifetime& life)
{
    const std::vector<float> audio(frames, value);
    const std::span<const float> channels[] = {audio};
    return std::shared_ptr<const Sample>(new Sample(rate48, channels), [&life](const Sample* s) {
        life.on_audio_thread = pun::engine::is_audio_thread();
        life.thread = std::this_thread::get_id();
        delete s;
        life.destroyed = true;
    });
}

bool wait_for(const std::atomic<bool>& flag)
{
    for (int i = 0; i < 2000 && !flag.load(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds{1});
    }
    return flag.load();
}

} // namespace

// Building blocks ---------------------------------------------------------

TEST_CASE("sample stores channels with zero guard frames and rejects bad input", "[sampler][sample]")
{
    const std::vector<float> left = {0.1f, 0.2f, 0.3f};
    const std::vector<float> right = {-0.1f, -0.2f, -0.3f};
    const auto stereo = Sample::make_stereo(44100.0, left, right);
    CHECK(stereo->frames() == 3);
    CHECK(stereo->channel_count() == 2);
    CHECK(stereo->sample_rate() == 44100.0);
    CHECK(stereo->channel(0)[2] == 0.3f);
    CHECK(stereo->channel(1)[1] == -0.2f);
    for (std::int64_t g = 1; g <= Sample::guard_frames; ++g) {
        CHECK(stereo->channel(0)[-g] == 0.0f);
        CHECK(stereo->channel(1)[2 + g] == 0.0f);
    }
    const auto mono = Sample::make_mono(48000.0, left);
    CHECK(mono->channel(1) == mono->channel(0));

    CHECK_THROWS_AS(Sample::make_mono(48000.0, std::vector<float>{}), std::invalid_argument);
    CHECK_THROWS_AS(Sample::make_mono(0.0, left), std::invalid_argument);
    CHECK_THROWS_AS(Sample::make_stereo(48000.0, left, std::vector<float>{1.0f}), std::invalid_argument);
}

TEST_CASE("linear resampler interpolates between neighbouring frames", "[sampler][resampler]")
{
    const std::vector<float> v = {0.0f, 1.0f, -1.0f, 0.5f};
    const auto s = Sample::make_mono(48000.0, v);
    const LinearResampler r;
    CHECK(r.read(s->channel(0), 0.0, 1.0) == 0.0f);
    CHECK(r.read(s->channel(0), 1.0, 1.0) == 1.0f);
    CHECK(r.read(s->channel(0), 0.25, 1.0) == 0.25f);
    CHECK(r.read(s->channel(0), 1.5, 1.0) == 0.0f);
    CHECK(r.read(s->channel(0), 3.5, 1.0) == 0.25f);  // towards the trailing guard zero
    CHECK(r.read(s->channel(0), -0.5, 1.0) == 0.0f);  // leading guard (reverse playback)
    CHECK(r.read(s->channel(0), 2.75, 1.0) == Catch::Approx(0.125f));
}

TEST_CASE("amp envelope ramps land exactly and the first frame is never silent", "[sampler][envelope]")
{
    AmpEnvelope env;
    AmpEnvelopeSettings s;
    s.attack_seconds = 4.0 / 1000.0; // 4 frames at 1 kHz
    s.decay_seconds = 2.0 / 1000.0;
    s.sustain_level = 0.5f;
    s.release_seconds = 5.0 / 1000.0;
    env.start(s, 1000.0);
    CHECK(env.next() == 0.25f);
    CHECK(env.next() == 0.5f);
    CHECK(env.next() == 0.75f);
    CHECK(env.next() == 1.0f);
    CHECK(env.next() == Catch::Approx(0.5 + 0.5 * AmpEnvelope::curve(0.5)).margin(1e-6)); // decay: exponential
    CHECK(env.next() == 0.5f);
    CHECK(env.stage() == AmpEnvelope::Stage::sustain);
    CHECK(env.next() == 0.5f);
    env.release();
    CHECK(env.stage() == AmpEnvelope::Stage::release);
    float last = 0.5f;
    for (int i = 0; i < 4; ++i) {
        const float l = env.next();
        CHECK(l < last);
        CHECK(l > 0.0f);
        last = l;
    }
    CHECK(env.next() == 0.0f);
    CHECK(env.idle());

    SECTION("zero times jump; zero sustain ends the note")
    {
        AmpEnvelope e;
        AmpEnvelopeSettings one_shot;
        one_shot.attack_seconds = 0.0;
        one_shot.decay_seconds = 2.0 / 1000.0;
        one_shot.sustain_level = 0.0f;
        e.start(one_shot, 1000.0);
        CHECK(e.level() == 1.0f);
        CHECK(e.next() == Catch::Approx(AmpEnvelope::curve(0.5)).margin(1e-6));
        CHECK(e.next() == 0.0f);
        CHECK(e.idle());
    }
}

// Pitch -------------------------------------------------------------------

// Keys other than the root, and fine tune, keep the duration and change the
// pitch since issue #9 (from the pitch cache, or a live shifter): see
// pitch_shift_test.cpp.

TEST_CASE("a 44.1 kHz sample in a 48 kHz engine plays at its own pitch at the root", "[sampler][pitch]")
{
    const auto sample = pun::test::sine_sample(440.0, 44100.0, 3.0, 0.8);
    {
        Engine engine;
        engine.prepare(rate48, 128);
        pun::test::publish_sampler(engine, sample, 69);
        const AudioBuffer out = play(engine, 60000, {{0, Command::make_note_on(69, 1.0f)}});
        const double measured =
            pun::test::estimate_frequency(std::span<const float>(out.channels[0]).subspan(4800, 48000), rate48);
        INFO("measured " << measured);
        CHECK(std::fabs(pun::test::cents_between(measured, 440.0)) < 2.0);
        CHECK(engine.voices().info(0).source == pun::engine::KeySource::root);
        CHECK(engine.voices().info(0).rate == 44100.0 / 48000.0);
    }
    for (const int note : {81, 57}) { // cached: the copy is read at the same rate, it has the pitch in it
        Engine engine(pun::test::manual_pitch_cache({}, 0));
        engine.prepare(rate48, 128);
        pun::test::publish_sampler(engine, sample, 69);
        pun::test::fill_pitch_cache(engine, {static_cast<std::uint8_t>(note)});
        (void)play(engine, 1000, {{0, Command::make_note_on(static_cast<std::uint8_t>(note), 1.0f)}});
        CHECK(engine.voices().info(0).source == pun::engine::KeySource::cached);
        CHECK(engine.voices().info(0).shift_semitones == note - 69);
        CHECK(engine.voices().info(0).rate == 44100.0 / 48000.0);
    }
}

// Clicks ------------------------------------------------------------------

TEST_CASE("note on, note off and a stolen voice don't click", "[sampler][clicks]")
{
    // An offset cosine, so the signal is far from 0 at any moment: starting,
    // stopping or cutting it without a ramp is a big step.
    const auto wave = pun::test::sine_wave(100.0, rate48, 3 * 48000, 0.3, std::acos(0.0), 0.6);
    const auto sample = Sample::make_mono(rate48, wave);
    const double amplitude = 0.9; // the signal's peak

    SECTION("note on and note off")
    {
        auto render = [&](AmpEnvelopeSettings amp) {
            Engine engine;
            engine.set_master_limit_on(false); // timing / bit-exact MAIN: no limiter delay (issue #51)
            engine.prepare(rate48, 128);
            pun::test::publish_sampler(engine, sample, 60, amp);
            return play(engine, 40000, {{1000, Command::make_note_on(60, 1.0f)}, {30000, Command::make_note_off(60)}});
        };
        const AmpEnvelopeSettings amp; // defaults
        const AudioBuffer out = render(amp);
        const auto s = std::span<const float>(out.channels[0]);
        // Bound: the signal's own largest step plus the envelope's step at
        // full level. A step discontinuity is far larger.
        const double steady = max_step(s, 10000, 29000);
        const double attack_bound = steady + amplitude / (amp.attack_seconds * rate48) + 1e-6;
        // The release curve is steepest at its start: k / (1 - exp(-k)) / R.
        const double release_bound = steady + amplitude * AmpEnvelope::curve_k / (1.0 - std::exp(-AmpEnvelope::curve_k)) /
                                                  (amp.release_seconds * rate48) +
                                     1e-6;
        CHECK(s[999] == 0.0f);
        CHECK(s[1000] != 0.0f);
        CHECK(max_step(s, 990, 1500) <= attack_bound);
        CHECK(max_step(s, 29990, 40000) <= release_bound);
        CHECK(pun::test::all_zero(s.subspan(30000 + static_cast<std::size_t>(amp.release_seconds * rate48) + 1)));

        // The same check catches the click the envelope prevents.
        const AudioBuffer raw = render(pun::test::instant_envelope());
        CHECK(max_step(raw.channels[0], 990, 1500) > 10 * attack_bound);
        CHECK(max_step(raw.channels[0], 29990, 40000) > 10 * release_bound);
    }

    SECTION("stealing")
    {
        auto render = [&](std::size_t fade_slots, bool check_state = false) {
            EngineConfig config = pun::test::manual_pitch_cache({}, 0);
            config.voices = 1;
            config.steal_fade_slots = fade_slots;
            auto engine = std::make_unique<Engine>(config);
            engine->set_master_limit_on(false); // timing / bit-exact MAIN: no limiter delay (issue #51)
            engine->prepare(rate48, 128);
            pun::test::publish_sampler(*engine, sample, 60);
            pun::test::fill_pitch_cache(*engine, {67}); // 67 plays its copy
            AudioBuffer a = play(*engine, 20010,
                                 {{1000, Command::make_note_on(60, 1.0f)}, {20000, Command::make_note_on(67, 1.0f)}});
            if (check_state) {
                // Just after the steal: the new note in voice 0, the old one fading in slot 1.
                const VoiceInfo v0 = engine->voices().info(0);
                const VoiceInfo v1 = engine->voices().info(1);
                CHECK(v0.note == 67);
                CHECK(v0.stage == AmpEnvelope::Stage::attack);
                CHECK(v1.note == 60);
                CHECK(v1.stage == AmpEnvelope::Stage::fade);
                CHECK(engine->voices().steals() == 1);
                CHECK(engine->voices().active_voices() == 1);
            }
            AudioBuffer b = play(*engine, 20000, {});
            if (check_state) {
                CHECK(engine->voices().info(1).stage == AmpEnvelope::Stage::idle);
            }
            a.channels[0].insert(a.channels[0].end(), b.channels[0].begin(), b.channels[0].end());
            return a;
        };
        const AudioBuffer out = render(8, true);
        const auto s = std::span<const float>(out.channels[0]);
        const double old_steady = max_step(s, 10000, 19900);
        const double new_steady = max_step(s, 25000, 35000);
        const double fade_frames = 48.0; // ~1 ms
        const AmpEnvelopeSettings amp;
        const double bound =
            old_steady + new_steady + amplitude / fade_frames + amplitude / (amp.attack_seconds * rate48) + 1e-6;
        CHECK(max_step(s, 19990, 20200) <= bound);

        // Without a fade slot the stolen voice is cut: a click.
        const AudioBuffer cut = render(0);
        CHECK(max_step(cut.channels[0], 19990, 20200) > 5 * bound);
    }
}

// Sample accuracy ---------------------------------------------------------

TEST_CASE("a note on at offset k starts at output frame k", "[sampler][timing]")
{
    const auto impulse = pun::test::impulse_sample(1000);
    for (const std::uint32_t k : {0u, 1u, 37u, 127u}) {
        INFO("k = " << k);
        {
            Engine engine;
            engine.set_master_limit_on(false); // timing / bit-exact MAIN: no limiter delay (issue #51)
            engine.prepare(rate48, 128);
            pun::test::publish_sampler(engine, impulse, 60, pun::test::instant_envelope());
            REQUIRE(engine.push_command(Command::make_note_on(60, 0.75f, k)));
            std::vector<float> out(128, -1.0f);
            float* ch[] = {out.data()};
            engine.render(ch, 1, 128);
            CHECK(first_nonzero(out) == static_cast<std::int64_t>(k));
            CHECK(out[k] == 0.75f);
            out[k] = 0.0f;
            CHECK(pun::test::all_zero(out));
        }
        {
            // Default (short) attack: still sounding from frame k.
            Engine engine;
            engine.set_master_limit_on(false); // timing / bit-exact MAIN: no limiter delay (issue #51)
            engine.prepare(rate48, 128);
            pun::test::publish_sampler(engine, impulse, 60);
            REQUIRE(engine.push_command(Command::make_note_on(60, 0.75f, k)));
            std::vector<float> out(128, -1.0f);
            float* ch[] = {out.data()};
            engine.render(ch, 1, 128);
            CHECK(first_nonzero(out) == static_cast<std::int64_t>(k));
        }
    }

    SECTION("at any absolute time, whatever the block sizes")
    {
        for (const std::uint32_t seed : {1u, 2u, 3u}) {
            Engine engine;
            engine.set_master_limit_on(false); // timing / bit-exact MAIN: no limiter delay (issue #51)
            engine.prepare(rate48, 512);
            pun::test::publish_sampler(engine, impulse, 60, pun::test::instant_envelope());
            const AudioBuffer out =
                play(engine, 20000, {{12345, Command::make_note_on(60, 0.5f)}}, 1, BlockSizes::random(1, 512, seed));
            CHECK(first_nonzero(out.channels[0]) == 12345);
            CHECK(out.channels[0][12345] == 0.5f);
        }
    }
}

TEST_CASE("a note off at offset k releases from output frame k", "[sampler][timing]")
{
    const auto dc = pun::test::dc_sample(1.0f, 48000);
    for (const std::uint32_t k : {1u, 64u, 127u}) {
        INFO("k = " << k);
        Engine engine;
        engine.set_master_limit_on(false); // timing / bit-exact MAIN: no limiter delay (issue #51)
        engine.prepare(rate48, 128);
        pun::test::publish_sampler(engine, dc, 60);
        (void)play(engine, 1024, {{0, Command::make_note_on(60, 1.0f)}}); // well past the attack
        REQUIRE(engine.push_command(Command::make_note_off(60, k)));
        std::vector<float> out(128);
        float* ch[] = {out.data()};
        engine.render(ch, 1, 128);
        for (std::uint32_t i = 0; i < k; ++i) {
            REQUIRE(out[i] == 1.0f);
        }
        CHECK(out[k] < 1.0f);
        CHECK(out[k] > 0.99f); // a release ramp, not a cut
        CHECK(engine.voices().info(0).stage == AmpEnvelope::Stage::release);
    }

    SECTION("with no release time the note stops at frame k")
    {
        Engine engine;
        engine.set_master_limit_on(false); // timing / bit-exact MAIN: no limiter delay (issue #51)
        engine.prepare(rate48, 128);
        pun::test::publish_sampler(engine, dc, 60, pun::test::instant_envelope());
        REQUIRE(engine.push_command(Command::make_note_on(60, 0.5f, 3)));
        REQUIRE(engine.push_command(Command::make_note_off(60, 77)));
        std::vector<float> out(128);
        float* ch[] = {out.data()};
        engine.render(ch, 1, 128);
        CHECK(pun::test::all_zero(std::span(out).subspan(0, 3)));
        for (std::size_t i = 3; i < 77; ++i) {
            REQUIRE(out[i] == 0.5f);
        }
        CHECK(pun::test::all_zero(std::span(out).subspan(77)));
        CHECK(engine.voices().active_voices() == 0);
    }
}

// Voice stealing ----------------------------------------------------------

TEST_CASE("a full pool steals the quietest released voice, else the oldest", "[sampler][stealing]")
{
    const auto dc = pun::test::dc_sample(1.0f, 48000);
    AmpEnvelopeSettings amp; // attack 96 frames, release 1440 frames at 48 kHz
    amp.release_seconds = 0.030; // the Release this test was written for (ADR 0195 made 200 ms the default)
    EngineConfig config = pun::test::manual_pitch_cache({}, 0);
    config.voices = 4;
    // Keys other than the root play their cached copies (issue #9): a copy's
    // frame i plays i frames after its note on.
    auto at = [](Engine& engine, std::uint8_t note, std::int64_t frame) {
        return static_cast<double>(engine.pitch_cache().copy(note)->channel(0)[frame]);
    };
    const std::vector<std::uint8_t> keys = {62, 64, 65, 67, 69};

    SECTION("released voices go first, the quietest of them")
    {
        Engine engine(config);
        engine.set_master_limit_on(false); // timing / bit-exact MAIN: no limiter delay (issue #51)
        engine.prepare(rate48, 128);
        pun::test::publish_sampler(engine, dc, 60, amp);
        pun::test::fill_pitch_cache(engine, keys);
        std::vector<Event> events;
        const AudioBuffer out = play(engine, 2101,
                                     {{0, Command::make_note_on(60, 0.5f)},
                                      {10, Command::make_note_on(62, 0.6f)},
                                      {20, Command::make_note_on(64, 0.7f)},
                                      {30, Command::make_note_on(65, 0.8f)},
                                      {1000, Command::make_note_off(62)}, // released first: quieter by 2000
                                      {1500, Command::make_note_off(64)},
                                      {2000, Command::make_note_on(67, 0.9f)}},
                                     1, BlockSizes::random(1, 128, 5), &events);
        // Voice slots fill in order: 60, 62, 64, 65. 62's slot now plays 67.
        CHECK(engine.voices().info(0).note == 60);
        CHECK(engine.voices().info(1).note == 67);
        CHECK(engine.voices().info(1).start_time == 2000);
        CHECK(engine.voices().info(2).note == 64);
        CHECK(engine.voices().info(2).stage == AmpEnvelope::Stage::release);
        CHECK(engine.voices().info(3).note == 65);
        CHECK(engine.voices().steals() == 1);

        // Output at 2100: 60 and 65 held, 64 releasing (600 of 1440 frames
        // in, on the release curve), 67 past its attack; 62 has faded out (48 frames).
        const double expected =
            0.5 + 0.8 * at(engine, 65, 2070) + 0.7 * AmpEnvelope::curve(601.0 / 1440.0) * at(engine, 64, 2080) + 0.9 * at(engine, 67, 100);
        CHECK(out.channels[0][2100] == Catch::Approx(expected).margin(1e-4));

        // Voice count: 1, 2, 3, 4, and no change at the steal.
        const auto counts = voice_count_events(events);
        REQUIRE(counts.size() == 4);
        for (std::size_t i = 0; i < 4; ++i) {
            CHECK(counts[i].payload.voice_count.active_voices == i + 1);
            CHECK(counts[i].sample_time == static_cast<std::int64_t>(10 * i));
        }
    }

    SECTION("with every voice held, the oldest")
    {
        Engine engine(config);
        engine.set_master_limit_on(false); // timing / bit-exact MAIN: no limiter delay (issue #51)
        engine.prepare(rate48, 128);
        pun::test::publish_sampler(engine, dc, 60, amp);
        pun::test::fill_pitch_cache(engine, keys);
        const AudioBuffer out = play(engine, 3000,
                                     {{0, Command::make_note_on(60, 0.9f)}, // oldest, and loudest
                                      {10, Command::make_note_on(62, 0.1f)},
                                      {20, Command::make_note_on(64, 0.2f)},
                                      {30, Command::make_note_on(65, 0.3f)},
                                      {1000, Command::make_note_on(67, 0.4f)}});
        CHECK(engine.voices().info(0).note == 67);
        CHECK(engine.voices().info(1).note == 62);
        CHECK(engine.voices().info(2).note == 64);
        CHECK(engine.voices().info(3).note == 65);
        CHECK(out.channels[0][2999] == Catch::Approx(0.1 * at(engine, 62, 2989) + 0.2 * at(engine, 64, 2979) +
                                                     0.3 * at(engine, 65, 2969) + 0.4 * at(engine, 67, 1999))
                                           .margin(1e-5));

        // The next steal takes the next oldest (62), not the newest.
        (void)play(engine, 100, {{3000, Command::make_note_on(69, 0.5f)}});
        CHECK(engine.voices().info(1).note == 69);
        CHECK(engine.voices().steals() == 2);
    }
}

// End of sample -----------------------------------------------------------

TEST_CASE("a note that reaches the end of its sample stops cleanly and frees its voice", "[sampler][end]")
{
    const auto dc = pun::test::dc_sample(1.0f, 1000);
    // The root, a cached key (the copy is as long as the sound) and a live
    // one (as long, after the shifter latency).
    for (const KeySource source : {KeySource::root, KeySource::cached, KeySource::live}) {
        const std::uint8_t note = source == KeySource::root ? 60 : 72;
        INFO("note " << int{note} << (source == KeySource::live ? " live" : ""));
        Engine engine(pun::test::manual_pitch_cache({}, 0));
        engine.set_master_limit_on(false); // timing / bit-exact MAIN: no limiter delay (issue #51)
        engine.prepare(rate48, 128);
        pun::test::publish_sampler(engine, dc, 60);
        if (source == KeySource::cached) {
            pun::test::fill_pitch_cache(engine, {note});
        }
        std::vector<Event> events;
        const AudioBuffer out = play(engine, 3000, {{100, Command::make_note_on(note, 1.0f)}}, 1,
                                     BlockSizes::random(1, 128, 11), &events);
        const auto s = std::span<const float>(out.channels[0]);
        const std::int64_t end = 100 + 1000 + (source == KeySource::live ? engine.voices().shifter_latency() : 0);
        CHECK(pun::test::all_zero(s.subspan(static_cast<std::size_t>(end))));
        if (source == KeySource::root) {
            CHECK(s[static_cast<std::size_t>(end - 1)] > 0.0f);
            CHECK(s[static_cast<std::size_t>(end - 1)] < 0.05f); // faded, not cut
            CHECK(max_step(s, static_cast<std::size_t>(end - 200), static_cast<std::size_t>(end + 2)) <=
                  1.0 / 48.0 + 1e-6);
        } else if (source == KeySource::cached) {
            // The last frame is the copy's, faded to 1/48 (~1 ms fade).
            const auto copy = engine.pitch_cache().copy(note);
            CHECK(s[static_cast<std::size_t>(end - 1)] == copy->channel(0)[999] * (1.0f / 48.0f));
        }
        CHECK(engine.voices().active_voices() == 0);
        CHECK(engine.voices().info(0).stage == AmpEnvelope::Stage::idle);
        CHECK(engine.voices().info(0).frames_played == end - 100);

        const auto counts = voice_count_events(events);
        REQUIRE(counts.size() == 2);
        CHECK(counts[0].payload.voice_count.active_voices == 1);
        CHECK(counts[0].sample_time == 100);
        CHECK(counts[1].payload.voice_count.active_voices == 0);
        CHECK(counts[1].sample_time == end);
    }
}

// Output channels ---------------------------------------------------------

TEST_CASE("stereo samples play left and right; mono output takes their average", "[sampler]")
{
    const auto stereo = Sample::make_stereo(rate48, std::vector<float>(4800, 0.5f), std::vector<float>(4800, 0.25f));
    Engine engine;
    engine.prepare(rate48, 128);
    pun::test::publish_sampler(engine, stereo, 60, pun::test::instant_envelope());
    const AudioBuffer two = play(engine, 1000, {{0, Command::make_note_on(60, 1.0f)}}, 3);
    CHECK(two.channels[0][500] == 0.5f);
    CHECK(two.channels[1][500] == 0.25f);
    CHECK(pun::test::all_zero(two.channels[2]));
    const AudioBuffer one = play(engine, 100, {}, 1);
    CHECK(one.channels[0][50] == 0.375f);
}

// Determinism -------------------------------------------------------------

TEST_CASE("polyphony with stealing is bit-identical for any block sizes", "[sampler][determinism]")
{
    std::mt19937 rng(42);
    Script script;
    for (std::int64_t t = 0; t < 96000; t += std::uniform_int_distribution<std::int64_t>(0, 1200)(rng)) {
        const auto note = static_cast<std::uint8_t>(std::uniform_int_distribution<int>(36, 96)(rng));
        if (std::uniform_int_distribution<int>(0, 2)(rng) == 0) {
            script.push_back({t, Command::make_note_off(note)});
        } else {
            script.push_back({t, Command::make_note_on(note, std::uniform_real_distribution<float>(0.1f, 1.0f)(rng))});
        }
    }
    const auto sample = pun::test::sine_sample(pun::test::middle_c_hz, rate48, 0.2, 0.3);
    auto render = [&](BlockSizes blocks, std::vector<Event>& events) {
        EngineConfig config = pun::test::manual_pitch_cache({}, 0);
        config.voices = 8;
        config.steal_fade_slots = 2; // also hit "every fade slot busy"
        Engine engine(config);
        engine.prepare(rate48, 512);
        pun::test::publish_sampler(engine, sample, 60);
        std::vector<std::uint8_t> keys; // every key plays its cached copy
        for (int k = 36; k <= 96; ++k) {
            keys.push_back(static_cast<std::uint8_t>(k));
        }
        pun::test::fill_pitch_cache(engine, keys);
        AudioBuffer out = play(engine, 100000, script, 2, std::move(blocks), &events);
        CHECK(engine.voices().steals() > 10);
        return out;
    };
    std::vector<Event> e_fixed;
    std::vector<Event> e_random;
    std::vector<Event> e_one;
    const AudioBuffer fixed = render(BlockSizes::fixed(128), e_fixed);
    const AudioBuffer random = render(BlockSizes::random(1, 512, 9), e_random);
    const AudioBuffer one = render(BlockSizes::fixed(1), e_one);
    CHECK(pun::test::rms(fixed.channels[0]) > 0.05);
    CHECK(fixed == random);
    CHECK(fixed == one);

    const auto c_fixed = voice_count_events(e_fixed);
    const auto c_random = voice_count_events(e_random);
    const auto c_one = voice_count_events(e_one);
    REQUIRE(c_fixed.size() > 20);
    REQUIRE(c_random.size() == c_fixed.size());
    REQUIRE(c_one.size() == c_fixed.size());
    for (std::size_t i = 0; i < c_fixed.size(); ++i) {
        CHECK(c_random[i].sample_time == c_fixed[i].sample_time);
        CHECK(c_random[i].payload.voice_count.active_voices == c_fixed[i].payload.voice_count.active_voices);
        CHECK(c_one[i].sample_time == c_fixed[i].sample_time);
        CHECK(c_fixed[i].payload.voice_count.active_voices <= 8);
        if (i > 0) {
            CHECK(c_fixed[i].sample_time >= c_fixed[i - 1].sample_time);
        }
    }
}

// Sample lifetime ---------------------------------------------------------

TEST_CASE("a voice keeps its sample alive across a snapshot swap; housekeeping frees it after", "[sampler][lifetime]")
{
    SampleLifetime life;
    const auto main_thread = std::this_thread::get_id();
    EngineConfig config;
    config.housekeeping_period = std::chrono::milliseconds{1};
    Engine engine(config);
    engine.prepare(rate48, 128);
    engine.publish(pun::test::sampler_snapshot(tracked_dc_sample(0.5f, 480000, life), 60,
                                               pun::test::instant_envelope()));
    AudioBuffer out = play(engine, 1000, {{0, Command::make_note_on(60, 1.0f)}});
    CHECK(out.channels[0][999] == 0.5f);

    // Replace the sample while the note plays. Only the old snapshot holds it.
    // (Rooted at 64, so the new note plays it as is.)
    engine.publish(pun::test::sampler_snapshot(pun::test::dc_sample(0.25f, 480000), 64, pun::test::instant_envelope()));
    out = play(engine, 1000, {{1500, Command::make_note_on(64, 1.0f)}});
    CHECK(engine.held_snapshots() == 1);
    std::this_thread::sleep_for(std::chrono::milliseconds{30}); // housekeeping runs many times
    CHECK_FALSE(life.destroyed.load());
    out = play(engine, 1000, {});
    CHECK(out.channels[0][500] == 0.75f); // the old note still reads the old sample
    CHECK_FALSE(life.destroyed.load());

    // Once the old note ends, its snapshot (and the sample) go to housekeeping.
    out = play(engine, 1000, {{3000, Command::make_note_off(60)}});
    CHECK(out.channels[0][999] == 0.25f);
    CHECK(engine.held_snapshots() == 0);
    REQUIRE(wait_for(life.destroyed));
    CHECK_FALSE(life.on_audio_thread.load());
    CHECK(life.thread != main_thread);

    SECTION("a fading stolen voice keeps its sample too")
    {
        SampleLifetime life2;
        EngineConfig one;
        one.voices = 1;
        Engine e(one);
        e.prepare(rate48, 64);
        e.publish(pun::test::sampler_snapshot(tracked_dc_sample(0.5f, 48000, life2), 60));
        (void)play(e, 64, {{0, Command::make_note_on(60, 1.0f)}});
        e.publish(pun::test::sampler_snapshot(pun::test::dc_sample(0.25f, 48000), 62));
        (void)play(e, 64, {{100, Command::make_note_on(62, 1.0f)}}); // steals; old voice fades over 48 frames
        CHECK(e.held_snapshots() == 1);
        CHECK(e.voices().info(1).stage == AmpEnvelope::Stage::fade);
        (void)play(e, 128, {});
        CHECK(e.held_snapshots() == 0);
        CHECK(wait_for(life2.destroyed));
    }

    SECTION("destroying the engine while a voice holds an old snapshot frees it")
    {
        SampleLifetime life3;
        {
            Engine e;
            e.prepare(rate48, 64);
            e.publish(pun::test::sampler_snapshot(tracked_dc_sample(0.5f, 48000, life3), 60));
            (void)play(e, 64, {{0, Command::make_note_on(60, 1.0f)}});
            e.publish(pun::test::sampler_snapshot(pun::test::dc_sample(0.25f, 48000), 60));
            (void)play(e, 64, {});
            CHECK(e.held_snapshots() == 1);
        }
        CHECK(life3.destroyed.load());
    }
}

// Real-time safety --------------------------------------------------------

TEST_CASE("64 voices, stealing and sample swaps run under the audio-thread guard", "[sampler][realtime][rt-guard]")
{
    ViolationLog log;
    std::uint32_t max_voices = 0;
    std::uint64_t steals = 0;
    {
        EngineConfig config = pun::test::manual_pitch_cache({}, 0);
        config.violation_handler = &ViolationLog::record;
        config.violation_context = &log;
        config.housekeeping_period = std::chrono::milliseconds{1};
        config.snapshot_retire_capacity = 4;
        Engine engine(config);
        REQUIRE(engine.voices().voice_count() == 64);
        engine.prepare(rate48, 256);
        const auto shared = pun::test::sine_sample(pun::test::middle_c_hz, rate48, 0.25, 0.05);
        engine.publish(pun::test::sampler_snapshot(shared, 60));
        // Every key cached for the shared sample. Each swap to a fresh sample
        // invalidates the cache: its keys then play live (while a shifter is
        // free) or the shared sample's copies (stale), until the swap back.
        std::vector<std::uint8_t> keys;
        for (int k = 24; k < 104; ++k) {
            keys.push_back(static_cast<std::uint8_t>(k));
        }
        pun::test::fill_pitch_cache(engine, keys);

        BlockSizes blocks = BlockSizes::random(1, 256, 3);
        std::vector<float> left(256);
        std::vector<float> right(256);
        float* channels[] = {left.data(), right.data()};
        Event e{};
        for (int i = 0; i < 3000; ++i) {
            // Many more notes than voices, held for a while, so the pool is
            // full and stealing most of the time.
            const auto note = static_cast<std::uint8_t>(24 + (i * 7) % 80);
            (void)engine.push_command(Command::make_note_on(note, 0.5f, static_cast<std::uint32_t>(i % 200)));
            if (i % 4 == 0) {
                (void)engine.push_command(
                    Command::make_note_off(static_cast<std::uint8_t>(24 + ((i + 20) * 7) % 80), 0)); // played 60 notes ago
            }
            if (i % 5 == 0) {
                // Swap to a freshly loaded sample or back to the shared one.
                engine.publish(pun::test::sampler_snapshot(
                    i % 10 == 0 ? shared : pun::test::sine_sample(220.0, 44100.0, 0.5, 0.05), 60));
            }
            engine.render(channels, 2, blocks.next());
            while (engine.pop_event(e)) {
                if (e.type == EventType::voice_count) {
                    max_voices = std::max(max_voices, e.payload.voice_count.active_voices);
                }
            }
        }
        steals = engine.voices().steals();
    }
    CHECK(max_voices == 64);
    CHECK(steals > 100);
    CHECK(log.total() == 0);
}
