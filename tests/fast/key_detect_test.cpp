// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Key detection on the shaped sound, the root by hand and SET ROOT
// (issue #12, ADR 0006, 0024 step 4, 0021, 0025).

#include "support/live_note.hpp"
#include "support/offline_render.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/pitch_detect.hpp>
#include <pun/engine/resampler.hpp>
#include <pun/engine/sample.hpp>
#include <pun/engine/sound_shape.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <numbers>
#include <utility>
#include <vector>

using pun::engine::Command;
using pun::engine::detect_pitch;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::Event;
using pun::engine::EventType;
using pun::engine::KeySource;
using pun::engine::PitchDetection;
using pun::engine::ProjectSnapshot;
using pun::engine::RootOrigin;
using pun::engine::Sample;
using pun::engine::SoundShape;
using pun::engine::TimeMode;
using pun::test::note_frequency;
using pun::test::render_seconds;

namespace {

constexpr double rate = 48000.0;

enum class Wave { sine, saw, weak_fundamental };

const char* name(Wave w)
{
    switch (w) {
    case Wave::sine: return "sine";
    case Wave::saw: return "saw";
    case Wave::weak_fundamental: return "weak fundamental";
    }
    return "?";
}

// A band-limited tone: sine; saw (every harmonic at 1/k, up to 0.45 x the
// rate); or a harmonic tone whose fundamental is 26 dB below its second
// harmonic (harmonics 2..8 at 1/k, the first at 0.05).
std::vector<float> tone(Wave wave, double hz, double seconds, double amplitude = 0.5)
{
    const auto frames = static_cast<std::size_t>(seconds * rate);
    std::vector<double> sum(frames, 0.0);
    const int harmonics = wave == Wave::sine ? 1 : wave == Wave::saw ? static_cast<int>(0.45 * rate / hz) : 8;
    double peak = 0.0;
    for (int k = 1; k <= harmonics; ++k) {
        if (k * hz >= 0.45 * rate) {
            break;
        }
        const double a = wave == Wave::weak_fundamental && k == 1 ? 0.05 : 1.0 / k;
        const double w = 2.0 * std::numbers::pi * k * hz / rate;
        for (std::size_t i = 0; i < frames; ++i) {
            sum[i] += a * std::sin(w * static_cast<double>(i) + 0.3 * k);
        }
    }
    for (const double v : sum) {
        peak = std::max(peak, std::abs(v));
    }
    std::vector<float> out(frames);
    for (std::size_t i = 0; i < frames; ++i) {
        out[i] = static_cast<float>(amplitude * sum[i] / peak);
    }
    return out;
}

std::shared_ptr<const Sample> mono(const std::vector<float>& v)
{
    return Sample::make_mono(rate, v);
}

std::vector<float> white_noise(std::size_t frames, float amplitude = 0.5f)
{
    std::vector<float> v(frames);
    std::uint32_t x = 12345;
    for (float& s : v) {
        x = x * 1664525u + 1013904223u;
        s = amplitude * (static_cast<float>(x >> 8) / 8388608.0f - 1.0f);
    }
    return v;
}

EngineConfig manual_engine()
{
    EngineConfig config = pun::test::manual_pitch_cache();
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    return config;
}

std::unique_ptr<ProjectSnapshot> shaped(std::shared_ptr<const Sample> source, double speed = 1.0,
                                        std::int64_t start = 0, std::int64_t end = -1, std::uint8_t root = 60)
{
    auto s = pun::test::sampler_snapshot(nullptr, root, pun::test::instant_envelope());
    s->zone.source = std::move(source);
    s->zone.shape.mode = TimeMode::speed;
    s->zone.shape.speed = speed;
    s->zone.shape.start = start;
    s->zone.shape.end = end;
    return s;
}

std::vector<Event> drain(Engine& engine)
{
    std::vector<Event> events;
    Event e{};
    while (engine.pop_event(e)) {
        events.push_back(e);
    }
    return events;
}

double peak_of(const pun::test::AudioBuffer& b)
{
    double peak = 0.0;
    for (const auto& c : b.channels) {
        for (const float v : c) {
            peak = std::max(peak, static_cast<double>(std::abs(v)));
        }
    }
    return peak;
}

} // namespace

TEST_CASE("key: synthetic tones are detected within 10 cents, in the right octave")
{
    // Notes on and off the equal-tempered grid (+23 / -37 cents).
    const double notes[] = {28.0, 36.0, 45.23, 52.0, 57.0, 60.0, 64.63, 69.0, 76.0, 84.0, 91.0, 96.0};
    double worst = 0.0;
    for (const Wave wave : {Wave::sine, Wave::saw, Wave::weak_fundamental}) {
        double worst_wave = 0.0;
        for (const double note : notes) {
            const auto sound = mono(tone(wave, note_frequency(note), 2.0));
            const PitchDetection d = detect_pitch(*sound);
            const double error = (d.pitch - note) * 100.0;
            INFO(name(wave) << " note " << note << ": pitch " << d.pitch << " confidence " << d.confidence);
            CHECK(d.known);
            CHECK(d.note == static_cast<std::uint8_t>(std::lround(note)));
            CHECK(std::abs(error) <= 10.0);
            CHECK(d.confidence > 0.9);
            worst_wave = std::max(worst_wave, std::abs(error));
            std::printf("key detection, %s, note %.2f: %+.3f cents, confidence %.3f\n", name(wave), note, error,
                        d.confidence);
        }
        std::printf("key detection, %s, notes 28..96: worst %.3f cents\n", name(wave), worst_wave);
        worst = std::max(worst, worst_wave);
    }
    CHECK(worst <= 10.0);
    // Stereo: the channels are mixed.
    const auto left = tone(Wave::saw, note_frequency(62.0), 2.0);
    const auto stereo = Sample::make_stereo(rate, left, left);
    const PitchDetection d = detect_pitch(*stereo);
    CHECK(d.known);
    CHECK(d.note == 62);
    CHECK(std::abs(d.cents) <= 10.0);
}

TEST_CASE("key: a sound sped up by 1.5x is detected 7.02 ST higher than at 1x")
{
    const auto take = mono(tone(Wave::weak_fundamental, note_frequency(57.0), 4.0));
    Engine engine(manual_engine());
    engine.prepare(rate, 128);

    engine.publish(shaped(take, 1.0)); // as is
    REQUIRE(engine.analyze_key_next());
    const Engine::KeyStatus at_1x = engine.key_status();
    REQUIRE(at_1x.detection.known);

    engine.publish(shaped(take, 1.5));
    REQUIRE(engine.render_shape_next());
    REQUIRE(engine.analyze_key_next());
    const Engine::KeyStatus at_15x = engine.key_status();
    REQUIRE(at_15x.detection.known);

    const double st = at_15x.detection.pitch - at_1x.detection.pitch;
    std::printf("key detection, 1.5x vs 1x: %+.4f ST (expected %+.4f)\n", st, 12.0 * std::log2(1.5));
    CHECK(std::abs(st - 12.0 * std::log2(1.5)) <= 0.02);
    CHECK(at_1x.root_note == 57);
    CHECK(at_15x.root_note == 64); // 57 + 7.02 ST: E, +2 cents
    CHECK(at_15x.origin == RootOrigin::detected);
    CHECK(at_15x.root_cents == std::round(at_15x.detection.cents));
}

TEST_CASE("key: noise and silence are unknown and play as C3")
{
    const PitchDetection noise = detect_pitch(*mono(white_noise(96000)));
    const PitchDetection silence = detect_pitch(*mono(std::vector<float>(96000, 0.0f)));
    std::printf("key detection: noise confidence %.3f (%u of %u frames voiced), silence %.3f\n", noise.confidence,
                noise.voiced, noise.considered, silence.confidence);
    CHECK_FALSE(noise.known);
    CHECK_FALSE(silence.known);
    CHECK(silence.considered == 0);

    for (const bool is_noise : {true, false}) {
        INFO((is_noise ? "noise" : "silence"));
        const auto sound = mono(is_noise ? white_noise(96000) : std::vector<float>(96000, 0.0f));
        Engine engine(manual_engine());
        engine.prepare(rate, 128);
        engine.publish(shaped(sound, 1.0, 0, -1, 69)); // given root 69 until the analysis lands
        CHECK(engine.key_status().origin == RootOrigin::given);
        CHECK(engine.key_status().root_note == 69);
        REQUIRE(engine.analyze_key_next());
        const Engine::KeyStatus k = engine.key_status();
        CHECK(k.origin == RootOrigin::unknown);
        CHECK(k.root_note == 60);
        CHECK(k.root_cents == 0.0);
        // C3 plays the sound as is: the root path.
        pun::test::OfflineRenderOptions options;
        options.script = {{0, Command::make_note_on(60, 1.0f)}};
        (void)render_seconds(engine, 0.01, options);
        CHECK(engine.voices().info(0).source == KeySource::root);
    }
}

TEST_CASE("key: an unknown root keeps the original pitch on C3 at any speed (ADR 0150)")
{
    // A tone detection is told not to trust: its root is unknown, but its
    // pitch can still be measured in what plays.
    EngineConfig config = manual_engine();
    config.key_analyzer.detect.min_confidence = 2.0;
    const auto take = mono(tone(Wave::saw, note_frequency(57.0), 4.0));

    SECTION("at 1.5x: C3 plays the original pitch, other keys shift from there")
    {
        Engine engine(config);
        engine.prepare(rate, 128);
        engine.publish(shaped(take, 1.5));
        REQUIRE(engine.render_shape_next());
        REQUIRE(engine.analyze_key_next());
        const Engine::KeyStatus k = engine.key_status();
        CHECK(k.origin == RootOrigin::unknown);
        // 60 + 7.02 ST: G3 +1.96 cents.
        CHECK(k.root_note == 67);
        CHECK(std::abs(k.root_cents - 1.955) < 0.01);

        engine.request_pitch_keys(std::vector<std::uint8_t>{60, 62});
        REQUIRE(engine.pitch_cache().render_next());
        REQUIRE(engine.pitch_cache().render_next());
        for (const auto& [key, expected] : {std::pair{60, 57.0}, std::pair{62, 59.0}}) {
            INFO("key " << key);
            pun::test::OfflineRenderOptions options;
            options.channels = 1;
            const std::int64_t t = engine.sample_time();
            options.script = {{t, Command::make_note_on(static_cast<std::uint8_t>(key), 1.0f)},
                              {t + 47000, Command::make_note_off(static_cast<std::uint8_t>(key))}};
            const auto out = render_seconds(engine, 1.5, options);
            CHECK(engine.voices().active_voices() == 0);
            std::vector<float> held(out.channels[0].begin(), out.channels[0].begin() + 47000);
            const PitchDetection d = detect_pitch(*mono(held));
            std::printf("key: unknown root at 1.5x, key %d plays %.3f (the source: 57)\n", key, d.pitch);
            CHECK(std::abs(d.pitch - expected) < 0.05);
        }
    }

    SECTION("at 1x: C3 plays the sound as is, bit-exact as before the analysis")
    {
        pun::test::OfflineRenderOptions options;
        options.channels = 1;
        options.script = {{0, Command::make_note_on(60, 1.0f)}};
        Engine given(config); // the given root, C3, until the analysis lands
        given.prepare(rate, 128);
        given.publish(shaped(take, 1.0, 0, -1, 60));
        const auto before = render_seconds(given, 0.5, options);
        CHECK(given.key_status().origin == RootOrigin::given);

        Engine engine(config);
        engine.prepare(rate, 128);
        engine.publish(shaped(take, 1.0, 0, -1, 60));
        REQUIRE(engine.analyze_key_next());
        const Engine::KeyStatus k = engine.key_status();
        CHECK(k.origin == RootOrigin::unknown);
        CHECK(k.root_note == 60);
        CHECK(k.root_cents == 0.0);
        const auto after = render_seconds(engine, 0.5, options);
        CHECK(engine.voices().info(0).source == KeySource::root);
        CHECK(after.channels[0] == before.channels[0]);
        CHECK(peak_of(after) > 0.1);
    }
}

TEST_CASE("key: SET ROOT takes the next note on as the root, sounds nothing and leaves the mode")
{
    const auto take = mono(tone(Wave::sine, 220.0, 2.0)); // 57
    Engine engine(manual_engine());
    engine.prepare(rate, 128);
    engine.publish(shaped(take));
    REQUIRE(engine.analyze_key_next());
    REQUIRE(engine.key_status().root_note == 57);
    (void)drain(engine);

    engine.arm_set_root(true);
    CHECK(engine.key_status().set_root_armed);
    pun::test::OfflineRenderOptions options;
    std::vector<Event> events;
    options.events = &events; // the harness drains the queue
    options.script = {{100, Command::make_note_on(64, 1.0f)}, {5000, Command::make_note_off(64)}};
    const auto out = render_seconds(engine, 0.2, options);
    CHECK(peak_of(out) == 0.0); // not sounded
    CHECK(engine.voices().active_voices() == 0);
    CHECK_FALSE(engine.key_status().set_root_armed); // left the mode

    bool root_set = false;
    for (const Event& e : events) {
        if (e.type == EventType::root_set) {
            root_set = true;
            CHECK(e.payload.root_set.note == 64);
            CHECK(e.sample_time == 100);
        }
        CHECK(e.type != EventType::voice_count);
    }
    CHECK(root_set);

    // Applied off the audio thread (housekeeping within a period, or now).
    (void)engine.apply_pending_root();
    Engine::KeyStatus k = engine.key_status();
    CHECK(k.root_note == 64);
    CHECK(k.origin == RootOrigin::by_hand);

    // The next note sounds again, and plays the sound as is at the new root.
    const std::int64_t t = engine.sample_time();
    options.script = {{t + 10, Command::make_note_on(64, 1.0f)}};
    const auto again = render_seconds(engine, 0.1, options);
    CHECK(peak_of(again) > 0.1);
    CHECK(engine.voices().info(0).source == KeySource::root);

    // A note held from before SET ROOT keeps sounding through the SET ROOT
    // note's note off on the same key.
    engine.arm_set_root(true);
    const std::int64_t t2 = engine.sample_time();
    options.script = {{t2 + 10, Command::make_note_on(64, 1.0f)}, {t2 + 20, Command::make_note_off(64)}};
    (void)render_seconds(engine, 0.05, options);
    CHECK(engine.voices().active_voices() == 1);
}

TEST_CASE("key: re-runs on every trim or time change; the old root stays until the new one lands")
{
    // Half a second of A2 (57), then half a second of E3 (64).
    auto audio = tone(Wave::saw, note_frequency(57.0), 1.0);
    const auto second = tone(Wave::saw, note_frequency(64.0), 1.0);
    std::copy(second.begin() + 24000, second.end(), audio.begin() + 24000);
    const auto take = mono(audio);

    Engine engine(manual_engine());
    engine.prepare(rate, 128);
    engine.publish(shaped(take, 1.0, 0, 24000));
    REQUIRE(engine.render_shape_next());
    REQUIRE(engine.analyze_key_next());
    CHECK(engine.key_status().root_note == 57);
    (void)drain(engine);

    // A burst of trims onto the second half: one render, one analysis.
    for (int i = 0; i < 50; ++i) {
        engine.publish(shaped(take, 1.0, 24000 + 10 * i, 48000));
    }
    REQUIRE(engine.render_shape_next());
    Engine::KeyStatus k = engine.key_status();
    CHECK(k.analyzing);
    CHECK(k.root_note == 57); // the old root, while the new sound plays
    // A note meanwhile sounds (the old root, the new sound).
    pun::test::OfflineRenderOptions options;
    std::vector<Event> events;
    options.events = &events; // the harness drains the queue
    options.script = {{engine.sample_time(), Command::make_note_on(57, 1.0f)}};
    CHECK(peak_of(render_seconds(engine, 0.05, options)) > 0.1);

    REQUIRE(engine.analyze_key_next());
    CHECK_FALSE(engine.analyze_key_next());
    k = engine.key_status();
    CHECK_FALSE(k.analyzing);
    CHECK(k.root_note == 64);
    CHECK(k.analyses.analyses == 2);

    // The checklist: ANALYZING... then KEY, as events.
    for (const Event& e : drain(engine)) {
        events.push_back(e);
    }
    std::vector<pun::engine::KeyEvent> keys;
    for (const Event& e : events) {
        if (e.type == EventType::key) {
            keys.push_back(e.payload.key);
        }
    }
    REQUIRE(keys.size() >= 2);
    CHECK(keys.front().analyzing);
    CHECK(keys.front().root_note == 57);
    CHECK_FALSE(keys.back().analyzing);
    CHECK(keys.back().root_note == 64);
    CHECK(keys.back().origin == RootOrigin::detected);
    CHECK(keys.back().detected);
    CHECK(keys.back().confidence > 0.9f);
}

TEST_CASE("key: a root set by hand wins over detection until the source changes")
{
    const auto take = mono(tone(Wave::sine, note_frequency(57.0), 2.0));
    Engine engine(manual_engine());
    engine.prepare(rate, 128);
    engine.publish(shaped(take));
    REQUIRE(engine.analyze_key_next());
    REQUIRE(engine.key_status().root_note == 57);

    // - / + and fine.
    CHECK(engine.nudge_root(+2));
    CHECK(engine.key_status().root_note == 59);
    CHECK(engine.key_status().origin == RootOrigin::by_hand);
    CHECK(engine.set_root_cents(-12.0));
    CHECK(engine.key_status().root_note == 59);
    CHECK(std::abs(engine.key_status().root_cents + 12.0) < 1e-9);
    CHECK(engine.set_root(55, 0.0));

    // A later time change: detection runs but the root by hand stays,
    // moved by the varispeed (+7.02 ST).
    engine.publish(shaped(take, 1.5));
    REQUIRE(engine.render_shape_next());
    REQUIRE(engine.analyze_key_next());
    Engine::KeyStatus k = engine.key_status();
    CHECK(k.origin == RootOrigin::by_hand);
    CHECK(k.root_note == 62);
    CHECK(std::abs(k.root_cents - 1.955) < 0.01);
    CHECK(k.detection.note == 64); // what detection found meanwhile

    // Back to detection.
    CHECK(engine.clear_root());
    CHECK(engine.key_status().origin == RootOrigin::detected);
    CHECK(engine.key_status().root_note == 64);

    // A new source: the root by hand is gone.
    CHECK(engine.set_root(50));
    const auto other = mono(tone(Wave::saw, note_frequency(69.0), 2.0));
    engine.publish(shaped(other));
    REQUIRE(engine.analyze_key_next());
    k = engine.key_status();
    CHECK(k.origin == RootOrigin::detected);
    CHECK(k.root_note == 69);

    // A zone without a source keeps its given root; the controls do nothing.
    engine.publish(pun::test::sampler_snapshot(take, 57));
    CHECK_FALSE(engine.key_status().keyed);
    CHECK_FALSE(engine.set_root(40));
}

TEST_CASE("key: the analysed root reaches the voices (in tune, root included)")
{
    // 30 cents sharp of A2: root 57, fine tune -30.
    const auto take = mono(tone(Wave::saw, note_frequency(57.3), 2.0));
    Engine engine(manual_engine());
    engine.prepare(rate, 128);
    engine.publish(shaped(take));
    REQUIRE(engine.analyze_key_next());
    const Engine::KeyStatus k = engine.key_status();
    CHECK(k.root_note == 57);
    CHECK(k.root_cents == 30.0);
    engine.request_pitch_keys(std::vector<std::uint8_t>{69});
    REQUIRE(engine.pitch_cache().render_next()); // the copy for 69
    pun::test::OfflineRenderOptions options;
    options.channels = 1;
    options.script = {{0, Command::make_note_on(69, 1.0f)}};
    const auto out = render_seconds(engine, 1.0, options);
    const auto played = mono(out.channels[0]);
    const PitchDetection d = detect_pitch(*played);
    std::printf("key: 57.30 sound played on 69: %.3f\n", d.pitch);
    CHECK(std::abs(d.pitch - 69.0) < 0.05);
}

TEST_CASE("key: background analysis lands on its own")
{
    EngineConfig config = pun::test::manual_pitch_cache();
    Engine engine(config);
    engine.prepare(rate, 128);
    engine.publish(shaped(mono(tone(Wave::weak_fundamental, note_frequency(45.0), 2.0)), 1.25));
    REQUIRE(engine.wait_for_shape(std::chrono::seconds(10)));
    REQUIRE(engine.wait_for_key(std::chrono::seconds(10)));
    const Engine::KeyStatus k = engine.key_status();
    CHECK_FALSE(k.analyzing);
    CHECK(k.origin == RootOrigin::detected);
    CHECK(k.root_note == 49); // 45 + 3.86 ST
    std::printf("key analysis (2 s mono, this build): %.2f ms\n", k.analyses.last_seconds * 1000.0);
}

namespace {

struct LiveCase {
    const char* name;
    pun::test::LiveNote note;
};

// Live material as SOUND IN records it (issue #161): a pause, a note with a
// slow or fast attack, a decay into room noise, low levels.
std::vector<LiveCase> live_cases()
{
    std::vector<LiveCase> cases;
    pun::test::LiveNote n;
    n = {};
    n.note = 57.0; n.start_seconds = 0.3; n.attack_seconds = 0.25; n.vibrato_cents = 40.0; n.peak = 0.03; n.noise_dbfs = -55.0;
    cases.push_back({"a quiet voice, slow attack, vibrato (A2, -30 dBFS)", n});
    n = {};
    n.note = 52.0; n.start_seconds = 0.1; n.decay_seconds = 0.25; n.inharmonicity = 0.0005; n.peak = 0.3; n.noise_dbfs = -50.0;
    cases.push_back({"a plucked string dying into the room (E2)", n});
    n = {};
    n.note = 60.0; n.start_seconds = 0.15; n.decay_seconds = 0.5; n.inharmonicity = 0.0008; n.peak = 0.2; n.noise_dbfs = -45.0;
    cases.push_back({"a piano note, noisy room (C3)", n});
    n = {};
    n.note = 40.0; n.start_seconds = 0.2; n.decay_seconds = 0.6; n.peak = 0.2; n.noise_dbfs = -50.0;
    cases.push_back({"a bass note (E1)", n});
    n = {};
    n.note = 69.0; n.start_seconds = 0.5; n.attack_seconds = 0.1; n.vibrato_cents = 20.0; n.peak = 0.01; n.noise_dbfs = -60.0;
    cases.push_back({"a hum at -40 dBFS (A3)", n});
    return cases;
}

} // namespace

TEST_CASE("key: live material is detected: quiet, slow attacks, decays into room noise (issue #161)")
{
    for (const LiveCase& c : live_cases()) {
        INFO(c.name);
        const PitchDetection d = detect_pitch(*mono(pun::test::live_note(rate, c.note)));
        std::printf("key detection, live: %-52s pitch %6.2f, confidence %.3f (%u of %u frames voiced)\n", c.name,
                    d.pitch, d.confidence, d.voiced, d.considered);
        CHECK(d.known);
        CHECK(d.note == static_cast<std::uint8_t>(c.note.note));
        CHECK(std::abs(d.cents) <= 20.0); // the piano's stretched partials pull it ~17 cents sharp
        CHECK(d.confidence >= 0.6);
    }
    // Room noise alone, and a noise hit dying into it, stay unknown.
    pun::test::LiveNote room;
    room.peak = 0.0;
    std::vector<float> hit = pun::test::live_note(rate, room);
    const auto burst = white_noise(hit.size(), 0.5f);
    for (std::size_t i = 0; i < hit.size(); ++i) {
        hit[i] += burst[i] * static_cast<float>(std::exp(-static_cast<double>(i) / (0.1 * rate)));
    }
    for (const auto& [name, v] : {std::pair{"room noise", pun::test::live_note(rate, room)}, std::pair{"a noise hit", hit}}) {
        INFO(name);
        const PitchDetection d = detect_pitch(*mono(v));
        std::printf("key detection, live: %-52s confidence %.3f (%u of %u frames voiced)\n", name, d.confidence, d.voiced,
                    d.considered);
        CHECK_FALSE(d.known);
    }
}

TEST_CASE("key: live material lands as the detected root on the engine's own threads (issue #161)")
{
    // As the app runs it: the default config, shaping and analysis on the
    // engine's worker threads; the sound at SPEED 1x, as is.
    for (const LiveCase& c : live_cases()) {
        INFO(c.name);
        Engine engine(pun::test::manual_pitch_cache());
        engine.prepare(rate, 128);
        engine.publish(shaped(mono(pun::test::live_note(rate, c.note))));
        REQUIRE(engine.wait_for_shape(std::chrono::seconds(10)));
        REQUIRE(engine.wait_for_key(std::chrono::seconds(10)));
        const Engine::KeyStatus k = engine.key_status();
        CHECK_FALSE(k.analyzing);
        CHECK(k.origin == RootOrigin::detected);
        CHECK(k.root_note == static_cast<std::uint8_t>(c.note.note));
    }
}
