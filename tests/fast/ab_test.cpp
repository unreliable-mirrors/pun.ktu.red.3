// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// A/B dual sample (issue #17, ADR 0006, 0025, 0028, 0029): every key plays
// sound A at the key and sound B at the key + B's offset, each from its own
// root, cache and shape, mixed by the A/B balance. Offline renders, no device.

#include "support/offline_render.hpp"
#include "support/realtime_stress.hpp"
#include "support/signal_analysis.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/take.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <numbers>
#include <span>
#include <vector>

using pun::engine::AmpEnvelope;
using pun::engine::BalanceGains;
using pun::engine::Command;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::Event;
using pun::engine::EventType;
using pun::engine::KeySource;
using pun::engine::PlayDirection;
using pun::engine::ProjectSnapshot;
using pun::engine::Sample;
using pun::engine::SoundSlot;
using pun::engine::TakeResult;
using pun::engine::TrackSource;
using pun::engine::VoicePositionEvent;
using pun::test::AudioBuffer;
using pun::test::OfflineRenderOptions;
using pun::test::Script;

namespace {

constexpr double rate = 48000.0;

// A at 440 Hz and B at 660 Hz, both rooted at A4 (69): note 69 plays both
// as they are.
std::unique_ptr<ProjectSnapshot> ab_snapshot(float balance, int offset = 0, double a_seconds = 1.0,
                                             double b_seconds = 1.0)
{
    auto s = pun::test::sampler_snapshot(pun::test::sine_sample(440.0, rate, a_seconds, 0.25), 69,
                                         pun::test::instant_envelope());
    s->zone.b.sample = pun::test::sine_sample(660.0, rate, b_seconds, 0.25);
    s->zone.b.root_key = 69;
    s->zone.balance = balance;
    s->zone.b_offset_semitones = offset;
    return s;
}

// Publishes a copy of `snapshot` (the same sounds: the caches stay) and plays `note` from now.
AudioBuffer play(Engine& engine, const ProjectSnapshot& snapshot, std::uint8_t note, std::int64_t frames,
                 std::int64_t note_off = -1)
{
    engine.publish(std::make_unique<ProjectSnapshot>(snapshot));
    OfflineRenderOptions o;
    o.script.push_back({engine.sample_time(), Command::make_note_on(note, 1.0f)});
    if (note_off >= 0) {
        o.script.push_back({engine.sample_time() + note_off, Command::make_note_off(note)});
    }
    return pun::test::render_offline(engine, frames, o);
}

std::span<const float> window(const AudioBuffer& b, std::size_t from, std::size_t n)
{
    return std::span<const float>(b.channels[0]).subspan(from, n);
}

// The last non-zero frame + 1 of channel 0 (0: silent).
std::size_t sounding_frames(const AudioBuffer& b)
{
    const auto& c = b.channels[0];
    for (std::size_t i = c.size(); i > 0; --i) {
        if (c[i - 1] != 0.0f) {
            return i;
        }
    }
    return 0;
}

} // namespace

TEST_CASE("A/B: the balance is equal-power; a zone with one sound plays it at full level", "[ab][engine]")
{
    const BalanceGains half = pun::engine::balance_gains(0.5f, true, true);
    CHECK(half.a == Catch::Approx(std::sqrt(0.5)).epsilon(1e-6));
    CHECK(half.b == Catch::Approx(std::sqrt(0.5)).epsilon(1e-6));
    for (const float x : {0.0f, 0.1f, 0.3f, 0.5f, 0.77f, 1.0f}) {
        const BalanceGains g = pun::engine::balance_gains(x, true, true);
        CHECK(g.a * g.a + g.b * g.b == Catch::Approx(1.0).epsilon(1e-6)); // constant power
    }
    CHECK(pun::engine::balance_gains(0.0f, true, true).b == 0.0f);
    CHECK(pun::engine::balance_gains(1.0f, true, true).a == 0.0f);
    CHECK(pun::engine::balance_gains(0.9f, true, false).a == 1.0f); // B empty: A only
    CHECK(pun::engine::balance_gains(0.1f, false, true).b == 1.0f); // A empty: B only
}

TEST_CASE("A/B: balance 0, 0.5 and 1 give A only, an equal-power mix, B only", "[ab][engine]")
{
    Engine engine(pun::test::manual_pitch_cache());
    const auto measure = [&](float balance) {
        engine.prepare(rate, 128);
        const AudioBuffer out = play(engine, *ab_snapshot(balance), 69, 9600);
        const auto w = window(out, 2400, 4800);
        return std::pair{pun::test::dft_magnitude(w, rate, 440.0), pun::test::dft_magnitude(w, rate, 660.0)};
    };
    const auto [a0, b0] = measure(0.0f);
    const auto [ah, bh] = measure(0.5f);
    const auto [a1, b1] = measure(1.0f);
    const double full = a0; // A alone at full level
    REQUIRE(full > 0.05);
    CHECK(b0 < full * 1e-3); // A only
    CHECK(a1 < full * 1e-3); // B only
    CHECK(b1 == Catch::Approx(full).epsilon(0.01));
    CHECK(ah == Catch::Approx(full * std::sqrt(0.5)).epsilon(0.01));
    CHECK(bh == Catch::Approx(full * std::sqrt(0.5)).epsilon(0.01));
}

TEST_CASE("A/B: with B empty the zone plays exactly as a single sound, whatever the balance", "[ab][engine]")
{
    Engine engine(pun::test::manual_pitch_cache());
    engine.prepare(rate, 128);
    auto single = pun::test::sampler_snapshot(pun::test::a440_sample(), 69, pun::test::instant_envelope());
    const AudioBuffer reference = play(engine, *single, 69, 4800, 2400);
    auto empty_b = *single;
    empty_b.zone.balance = 0.9f;
    empty_b.zone.b_offset_semitones = -12;
    engine.prepare(rate, 128);
    const AudioBuffer with_balance = play(engine, empty_b, 69, 4800, 2400);
    CHECK(with_balance == reference);
}

TEST_CASE("A/B: B offset -12, -24 and +7 pitch B from its own root, A unchanged, same duration", "[ab][engine]")
{
    // A at 440 Hz rooted at A4, one second; B half a second.
    const int offset = GENERATE(-12, -24, 7);
    auto zone = ab_snapshot(1.0f, offset, 1.0, 0.5);
    // B: C5 at its own root (72), so key 69 + offset is offset - 3 semitones from it.
    zone->zone.b.sample = pun::test::sine_sample(pun::test::note_frequency(72), rate, 0.5, 0.25);
    zone->zone.b.root_key = 72;
    const auto make = [&](float balance, int b_offset) {
        ProjectSnapshot s = *zone;
        s.zone.balance = balance;
        s.zone.b_offset_semitones = b_offset;
        return s;
    };
    Engine engine(pun::test::manual_pitch_cache({}, 0));
    engine.set_master_limit_on(false); // timing / bit-exact MAIN: no limiter delay (issue #51)
    engine.prepare(rate, 128);
    engine.publish(std::make_unique<ProjectSnapshot>(make(1.0f, offset)));
    const std::uint8_t keys[] = {69};
    engine.request_pitch_keys(keys); // B's cache renders 69 + offset
    REQUIRE(engine.pitch_cache(SoundSlot::b).render_all() >= 1);
    CHECK(engine.pitch_cache(SoundSlot::a).render_all() == 0); // A plays its root: nothing to render
    const std::int64_t frames = static_cast<std::int64_t>(0.8 * rate);
    const AudioBuffer b_only = play(engine, make(1.0f, offset), 69, frames);
    CHECK(engine.voices().last_b_source() == KeySource::cached);
    CHECK(engine.voices().last_b_note() == 69 + offset);
    const double expected = 440.0 * std::exp2(offset / 12.0);
    const double measured = pun::test::peak_frequency(window(b_only, 4800, 9600), rate, expected / 1.1, expected * 1.1);
    CHECK(std::abs(pun::test::cents_between(measured, expected)) < 5.0);
    // B keeps its duration: a cached copy is exactly as long as B (0.5 s).
    CHECK(static_cast<double>(sounding_frames(b_only)) == Catch::Approx(0.5 * rate).margin(2.0));

    // A is unchanged by B's offset (balance 0: A alone, bit-exact).
    engine.set_master_limit_on(false); // timing / bit-exact MAIN: no limiter delay (issue #51)
    engine.prepare(rate, 128);
    const AudioBuffer a_offset = play(engine, make(0.0f, offset), 69, frames);
    engine.set_master_limit_on(false); // timing / bit-exact MAIN: no limiter delay (issue #51)
    engine.prepare(rate, 128);
    const AudioBuffer a_plain = play(engine, make(0.0f, 0), 69, frames);
    CHECK(a_offset == a_plain);
    const double a_freq = pun::test::peak_frequency(window(a_offset, 4800, 9600), rate, 400.0, 480.0);
    CHECK(std::abs(pun::test::cents_between(a_freq, 440.0)) < 5.0);
}

TEST_CASE("A/B: B played live (not cached yet) is pitched the same and its note is reported to B's cache", "[ab][engine]")
{
    Engine engine(pun::test::manual_pitch_cache({}, 0));
    engine.prepare(rate, 128);
    std::vector<Event> events;
    engine.publish(ab_snapshot(1.0f, -12));
    OfflineRenderOptions o;
    o.events = &events;
    o.script.push_back({0, Command::make_note_on(69, 1.0f)});
    const AudioBuffer out = pun::test::render_offline(engine, 24000, o);
    CHECK(engine.voices().last_b_source() == KeySource::live);
    const double measured = pun::test::peak_frequency(window(out, 9600, 9600), rate, 300.0, 360.0);
    CHECK(std::abs(pun::test::cents_between(measured, 330.0)) < 5.0); // 660 Hz an octave down
    CHECK(engine.pitch_cache(SoundSlot::b).render_next()); // note 57 is waiting
    CHECK(engine.pitch_cache(SoundSlot::b).copy(57) != nullptr);
    CHECK(engine.pitch_cache(SoundSlot::a).copy(57) == nullptr);
}

TEST_CASE("A/B: A and B with different S/E and lengths both play, end and release on their own", "[ab][engine]")
{
    EngineConfig config = pun::test::manual_pitch_cache();
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    Engine engine(config);
    engine.set_master_limit_on(false); // timing / bit-exact MAIN: no limiter delay (issue #51)
    engine.prepare(rate, 128);
    // A: 1 s source trimmed to 0.2..0.8 s; B: 0.5 s source trimmed to 0.1..0.3 s. Speed 1.
    auto s = ab_snapshot(0.5f, 0, 1.0, 0.5);
    s->zone.source = s->zone.sample;
    s->zone.shape.start = static_cast<std::int64_t>(0.2 * rate);
    s->zone.shape.end = static_cast<std::int64_t>(0.8 * rate);
    s->zone.b.source = s->zone.b.sample;
    s->zone.b.shape.start = static_cast<std::int64_t>(0.1 * rate);
    s->zone.b.shape.end = static_cast<std::int64_t>(0.3 * rate);
    engine.publish(std::move(s));
    CHECK(engine.playing_sound(SoundSlot::a) == nullptr); // new sources wait for their renders
    REQUIRE(engine.render_shape_next(SoundSlot::a));
    REQUIRE(engine.render_shape_next(SoundSlot::b));
    REQUIRE(engine.playing_sound(SoundSlot::a) != nullptr);
    REQUIRE(engine.playing_sound(SoundSlot::b) != nullptr);
    CHECK(engine.playing_sound(SoundSlot::a)->frames() == static_cast<std::int64_t>(0.6 * rate));
    CHECK(engine.playing_sound(SoundSlot::b)->frames() == static_cast<std::int64_t>(0.2 * rate));
    CHECK(engine.shape_status(SoundSlot::a).up_to_date);
    CHECK(engine.shape_status(SoundSlot::b).up_to_date);
    // Each sound is analysed on its own; the roots stay 69 until then.
    CHECK(engine.key_status(SoundSlot::a).analyzing);
    CHECK(engine.key_status(SoundSlot::b).analyzing);

    SECTION("held: B ends at its own end, the voice with A's")
    {
        std::vector<Event> events;
        OfflineRenderOptions o;
        o.events = &events;
        o.script.push_back({0, Command::make_note_on(69, 1.0f)});
        o.script.push_back({static_cast<std::int64_t>(1.0 * rate), Command::make_note_off(69)});
        const AudioBuffer out = pun::test::render_offline(engine, static_cast<std::int64_t>(0.25 * rate), o);
        CHECK(engine.voices().info(0, SoundSlot::a).stage != AmpEnvelope::Stage::idle);
        CHECK(engine.voices().info(0, SoundSlot::b).stage == AmpEnvelope::Stage::idle); // 0.2 s: done
        CHECK(engine.voices().active_voices() == 1);
        const auto both = window(out, 2400, 4800);
        CHECK(pun::test::dft_magnitude(both, rate, 660.0) > 0.03);
        const auto a_only = window(out, static_cast<std::size_t>(0.21 * rate), 1920);
        CHECK(pun::test::dft_magnitude(a_only, rate, 660.0) < 1e-3);
        CHECK(pun::test::dft_magnitude(a_only, rate, 440.0) > 0.03);
        OfflineRenderOptions more;
        more.events = &events;
        (void)pun::test::render_offline(engine, static_cast<std::int64_t>(0.5 * rate), more);
        CHECK(engine.voices().active_voices() == 0);
        // The voice ended at A's end (0.6 s), once.
        std::vector<std::int64_t> counts;
        for (const Event& e : events) {
            if (e.type == EventType::voice_count && e.payload.voice_count.active_voices == 0) {
                counts.push_back(e.sample_time);
            }
        }
        REQUIRE(counts.size() == 1);
        CHECK(static_cast<double>(counts[0]) == Catch::Approx(0.6 * rate).margin(2.0));
    }
    SECTION("released early: both layers release together")
    {
        OfflineRenderOptions o;
        o.script.push_back({engine.sample_time(), Command::make_note_on(69, 1.0f)});
        o.script.push_back({engine.sample_time() + 2400, Command::make_note_off(69)});
        const AudioBuffer out = pun::test::render_offline(engine, 4800, o);
        CHECK(engine.voices().active_voices() == 0); // instant release: both done
        CHECK(sounding_frames(out) <= 2400);
        CHECK(sounding_frames(out) > 2300);
    }
}

TEST_CASE("A/B: loop points are per sound; the same direction and the same tape on both act as one",
          "[ab][engine]")
{
    Engine engine(pun::test::manual_pitch_cache());
    engine.prepare(rate, 128);
    auto s = ab_snapshot(0.5f, 0, 1.0, 0.5);
    s->zone.loop.on = true;
    s->zone.loop.start = 24000;
    s->zone.loop.end = 36000;
    s->zone.b.loop.on = true;
    s->zone.b.loop.start = 4800;
    s->zone.b.loop.end = 9600;
    s->zone.tape.on = true;
    s->zone.tape.length_seconds = 0.4;
    s->zone.tape.rewind_seconds = 0.0;
    s->zone.tape_b = s->zone.tape; // issue #443: a set from before gives B the track's tape
    engine.publish(std::move(s));
    OfflineRenderOptions o;
    o.script.push_back({0, Command::make_note_on(69, 1.0f)});
    (void)pun::test::render_offline(engine, 4800, o);
    const auto a = engine.voices().info(0, SoundSlot::a);
    const auto b = engine.voices().info(0, SoundSlot::b);
    REQUIRE(a.stage != AmpEnvelope::Stage::idle);
    REQUIRE(b.stage != AmpEnvelope::Stage::idle);
    CHECK(a.loop.start == 24000.0);
    CHECK(a.loop.end == 36000.0);
    CHECK(b.loop.start == 4800.0);
    CHECK(b.loop.end == 9600.0);
    CHECK(engine.voices().loop(SoundSlot::b).end == 9600.0);
    CHECK(a.tape_left == b.tape_left);
    CHECK(a.note == 69);
    CHECK(b.note == 69);

    // Reverse: both layers turn (each sound set REV, issue #442).
    auto rev = ab_snapshot(0.5f, 0, 1.0, 0.5);
    rev->zone.loop = pun::engine::ZoneLoop{true, 24000, 36000};
    rev->zone.b.loop = pun::engine::ZoneLoop{true, 4800, 9600};
    rev->zone.tape.on = true;
    rev->zone.tape.length_seconds = 0.4;
    rev->zone.tape_b = rev->zone.tape;
    rev->zone.direction = PlayDirection::reverse;
    rev->zone.b_direction = PlayDirection::reverse;
    engine.publish(std::move(rev));
    (void)pun::test::render_offline(engine, 2400);
    CHECK(engine.voices().info(0, SoundSlot::a).rate < 0.0);
    CHECK(engine.voices().info(0, SoundSlot::b).rate < 0.0);

    // The tape ends the pair, once, at 0.4 s.
    (void)pun::test::render_offline(engine, static_cast<std::int64_t>(0.3 * rate));
    CHECK(engine.voices().active_voices() == 0);
    CHECK(engine.voices().tape_ends() == 1);
}

TEST_CASE("A/B: stealing takes the pair; playheads report both layers", "[ab][engine]")
{
    EngineConfig config = pun::test::manual_pitch_cache({}, 0);
    config.voices = 2;
    config.steal_fade_slots = 1;
    config.voice_position_hz = 1000.0;
    Engine engine(config);
    engine.prepare(rate, 128);
    engine.publish(ab_snapshot(0.5f, 0));
    std::vector<Event> events;
    OfflineRenderOptions o;
    o.events = &events;
    o.script.push_back({0, Command::make_note_on(69, 1.0f)});
    o.script.push_back({100, Command::make_note_on(69, 0.8f)});
    o.script.push_back({200, Command::make_note_on(69, 0.6f)}); // steals the oldest pair
    (void)pun::test::render_offline(engine, 1200, o);
    CHECK(engine.voices().steals() == 1);
    CHECK(engine.voices().active_voices() == 2);
    for (std::size_t slot = 0; slot < 2; ++slot) {
        const auto a = engine.voices().info(slot, SoundSlot::a);
        const auto b = engine.voices().info(slot, SoundSlot::b);
        CHECK(a.stage != AmpEnvelope::Stage::idle);
        CHECK(b.stage != AmpEnvelope::Stage::idle);
        CHECK(a.start_time == b.start_time);
        CHECK(a.velocity == b.velocity);
    }
    // The fade slot faded both layers of the stolen pair.
    CHECK(engine.voices().info(2, SoundSlot::a).stage == AmpEnvelope::Stage::idle);
    CHECK(engine.voices().info(2, SoundSlot::b).stage == AmpEnvelope::Stage::idle);
    // The last round: 4 playheads, two of them B's.
    std::vector<VoicePositionEvent> round;
    for (const Event& e : events) {
        if (e.type == EventType::voice_position) {
            const auto& p = e.payload.voice_position;
            if (p.index == 0) {
                round.clear();
            }
            round.push_back(p);
        }
    }
    REQUIRE(round.size() == 4);
    CHECK(round[0].count == 4);
    CHECK(std::count_if(round.begin(), round.end(), [](const VoicePositionEvent& p) { return p.is_b(); }) == 2);
    CHECK(round[1].is_b());
    CHECK(round[1].slot() == round[0].slot());

    // One note off releases both layers of every voice on the key.
    OfflineRenderOptions off;
    off.script.push_back({engine.sample_time(), Command::make_note_off(69)});
    (void)pun::test::render_offline(engine, 128, off);
    CHECK(engine.voices().active_voices() == 0);
}

TEST_CASE("A/B: a moved balance glides; a new note starts at it", "[ab][engine]")
{
    Engine engine(pun::test::manual_pitch_cache());
    engine.prepare(rate, 128);
    engine.publish(ab_snapshot(0.0f));
    OfflineRenderOptions o;
    o.script.push_back({0, Command::make_note_on(69, 1.0f)});
    (void)pun::test::render_offline(engine, 480, o);
    CHECK(engine.voices().info(0, SoundSlot::a).mix == 1.0f);
    CHECK(engine.voices().info(0, SoundSlot::b).mix == 0.0f);
    engine.publish(ab_snapshot(1.0f));
    const AudioBuffer glide = pun::test::render_offline(engine, 240);
    const float mid = engine.voices().info(0, SoundSlot::b).mix;
    CHECK(mid > 0.3f); // 5 ms in: ~63%
    CHECK(mid < 0.9f);
    // No step: the largest frame-to-frame change stays that of the sines.
    float largest = 0.0f;
    for (std::size_t i = 1; i < glide.frames(); ++i) {
        largest = std::max(largest, std::abs(glide.channels[0][i] - glide.channels[0][i - 1]));
    }
    CHECK(largest < 0.03f); // 0.25 x 2 pi x 660 / 48000 = 0.0216
    (void)pun::test::render_offline(engine, 4800);
    CHECK(engine.voices().info(0, SoundSlot::b).mix == 1.0f);
    CHECK(engine.voices().info(0, SoundSlot::a).mix == 0.0f);
}

namespace {

// STOP INTO B: a 220 Hz tone on input 0, the copier run after each block.
struct ToneFeeder {
    Engine& engine;
    std::int64_t now = 0;
    std::vector<Event> events;

    void run_to(std::int64_t end)
    {
        std::vector<float> in(512), l(512), r(512);
        while (now < end) {
            const auto n = static_cast<std::uint32_t>(std::min<std::int64_t>(512, end - now));
            for (std::uint32_t i = 0; i < n; ++i) {
                in[i] = 0.5f * static_cast<float>(
                                   std::sin(2.0 * std::numbers::pi * 220.0 * static_cast<double>(now + i) / rate));
            }
            const float* inputs[] = {in.data()};
            float* outputs[] = {l.data(), r.data()};
            engine.render(inputs, 1, outputs, 2, n);
            now += n;
            (void)engine.copy_takes();
            Event e{};
            while (engine.pop_event(e)) {
                events.push_back(e);
            }
        }
    }
};

} // namespace

TEST_CASE("A/B: STOP INTO B keeps the take into B and leaves A untouched", "[ab][take][engine]")
{
    EngineConfig config = pun::test::manual_pitch_cache();
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    Engine engine(config);
    engine.prepare(rate, 512);
    auto s = ab_snapshot(0.5f, -12);
    s->zone.b.sample = nullptr; // B empty
    const auto a_sample = s->zone.sample;
    engine.publish(std::move(s));
    REQUIRE(engine.set_track_source(0, TrackSource::mono(0)));
    REQUIRE(engine.set_take_length(0, 1).fits);
    ToneFeeder feed{engine};
    feed.run_to(static_cast<std::int64_t>(2.5 * rate)); // past bar 1 (2 s at 120 BPM)
    REQUIRE(engine.press_stop(0, SoundSlot::b));
    feed.run_to(static_cast<std::int64_t>(4.0 * rate) + 1024); // the bar line at 4 s, then the copy
    const auto take = engine.last_take(0);
    REQUIRE(take.result == TakeResult::kept);
    CHECK(take.into == SoundSlot::b);
    CHECK(engine.playing_sound(SoundSlot::b) == take.sound);
    CHECK(engine.playing_sound(SoundSlot::a) == a_sample); // A untouched
    CHECK_FALSE(engine.key_status(SoundSlot::a).keyed);   // A has no source: nothing to detect
    CHECK(engine.key_status(SoundSlot::b).keyed);
    CHECK(engine.key_status(SoundSlot::b).analyzing);
    bool event = false;
    for (const Event& e : feed.events) {
        if (e.type == EventType::take && e.payload.take.result == TakeResult::kept) {
            event = e.payload.take.sound == 1;
        }
    }
    CHECK(event);
    REQUIRE(engine.analyze_key_next(SoundSlot::b));
    CHECK(engine.key_status(SoundSlot::b).root_note == 57); // A3: B's own root
    feed.run_to(feed.now + 512);
    // A plays on, B the take from its own root: A4 plays A as is (its root
    // 69) and B at 69 - 12 = 57, B's root: as is too.
    REQUIRE(engine.push_command(Command::make_note_on(69, 1.0f)));
    feed.run_to(feed.now + 512);
    CHECK(engine.voices().info(0, SoundSlot::a).sample == a_sample.get());
    CHECK(engine.voices().info(0, SoundSlot::a).source == KeySource::root);
    CHECK(engine.voices().info(0, SoundSlot::b).sample == take.sound.get());
    CHECK(engine.voices().info(0, SoundSlot::b).source == KeySource::root);
    REQUIRE(engine.push_command(Command::make_note_off(69)));

    // STOP (into A) afterwards replaces A, keeping B.
    const auto b_take = take.sound;
    REQUIRE(engine.press_stop(0));
    feed.run_to(static_cast<std::int64_t>(6.0 * rate) + 1024);
    REQUIRE(engine.last_take(0).result == TakeResult::kept);
    CHECK(engine.last_take(0).into == SoundSlot::a);
    CHECK(engine.playing_sound(SoundSlot::a) == engine.last_take(0).sound);
    CHECK(engine.playing_sound(SoundSlot::b) == b_take);
}

TEST_CASE("A/B: KEEP A and REC A over a sound replace A alone, the zone and A's time mode kept (ADR 0127)",
          "[ab][take][engine]")
{
    EngineConfig config = pun::test::manual_pitch_cache();
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    Engine engine(config);
    engine.prepare(rate, 512);
    auto s = ab_snapshot(0.3f, -12);
    // A with a source in SPEED (x1.5), a set-up zone around it.
    s->zone.source = s->zone.sample;
    s->zone.shape.mode = pun::engine::TimeMode::speed;
    s->zone.shape.speed = 1.5;
    s->zone.amp.attack_seconds = 0.25;
    s->zone.filter.type = pun::engine::FilterType::low_pass;
    s->zone.filter.cutoff_hz = 900.0;
    s->zone.direction = PlayDirection::reverse;
    s->zone.tape.on = true;
    s->zone.loop = pun::engine::ZoneLoop{true, 100, 4000};
    const auto b_sample = s->zone.b.sample;
    engine.publish(std::move(s));
    REQUIRE(engine.set_track_source(0, TrackSource::mono(0)));
    ToneFeeder feed{engine};
    feed.run_to(static_cast<std::int64_t>(2.5 * rate));
    REQUIRE(engine.press_keep(0, 1, SoundSlot::a)); // KEEP A 1
    feed.run_to(static_cast<std::int64_t>(4.0 * rate) + 1024);
    const auto take = engine.last_take(0);
    REQUIRE(take.result == TakeResult::kept);
    CHECK(take.into == SoundSlot::a);
    auto z = engine.track_zone(0);
    REQUIRE(z.has_value());
    CHECK(z->source == take.sound);
    // The rest of the zone as it was; B untouched.
    CHECK(z->amp.attack_seconds == 0.25);
    CHECK(z->filter.type == pun::engine::FilterType::low_pass);
    CHECK(z->filter.cutoff_hz == 900.0);
    CHECK(z->direction == PlayDirection::reverse);
    CHECK(z->tape.on);
    CHECK(z->balance == 0.3f);
    CHECK(z->b_offset_semitones == -12);
    CHECK(z->b.sample == b_sample);
    // The new A: SPEED kept, played as taken (x1); S..E the whole take; loop default.
    CHECK(z->shape.mode == pun::engine::TimeMode::speed);
    CHECK(z->shape.speed == 1.0);
    CHECK(z->shape.start == 0);
    CHECK(z->shape.end < 0);
    CHECK_FALSE(z->loop.on);
    CHECK(z->loop.end < 0);
    CHECK(engine.key_status(SoundSlot::a).analyzing); // the root found again

    // REC A: a tap starts, a tap stops and keeps, into A; B still as it was.
    REQUIRE(engine.press_take_rec(0, SoundSlot::a));
    feed.run_to(feed.now + 24000);
    REQUIRE(engine.press_take_rec(0, SoundSlot::b)); // either REC stops it, into A
    feed.run_to(feed.now + 2048);
    REQUIRE(engine.last_take(0).result == TakeResult::kept);
    CHECK(engine.last_take(0).into == SoundSlot::a);
    z = engine.track_zone(0);
    CHECK(z->source == engine.last_take(0).sound);
    CHECK(z->shape.mode == pun::engine::TimeMode::speed);
    CHECK(z->b.sample == b_sample);
    CHECK(z->direction == PlayDirection::reverse);
}


TEST_CASE("A/B: note on/off, steals, balance, offset, loop, reverse and tape don't allocate or lock", "[ab][engine][realtime][rt-guard]")
{
    if constexpr (pun::engine::audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        EngineConfig config = pun::test::manual_pitch_cache({}, 2);
        config.voices = 4;
        config.steal_fade_slots = 2;
        config.live_shifters = 3;
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        engine.prepare(rate, 128);
        auto s = ab_snapshot(0.3f, -12, 1.0, 0.5);
        s->zone.b.loop = pun::engine::ZoneLoop{true, 2400, 12000};
        engine.publish(std::move(s));
        (void)pun::test::fill_pitch_cache(engine);
        (void)engine.pitch_cache(SoundSlot::b).render_all();
        // Chords from now on: more notes than voices, so pairs are stolen.
        const auto options = [&engine] {
            OfflineRenderOptions o;
            const std::int64_t t0 = engine.sample_time();
            for (int i = 0; i < 40; ++i) {
                const auto note = static_cast<std::uint8_t>(60 + (i * 5) % 17);
                o.script.push_back({t0 + i * 200, Command::make_note_on(note, 0.7f)});
                o.script.push_back({t0 + i * 200 + 1500, Command::make_note_off(note)});
            }
            o.blocks = pun::test::BlockSizes::random(1, 128, 17);
            return o;
        };
        (void)pun::test::render_offline(engine, 12000, options());
        auto moved = ab_snapshot(0.8f, 7, 1.0, 0.5);
        moved->zone.b.loop = pun::engine::ZoneLoop{true, 4800, 9600};
        moved->zone.loop = pun::engine::ZoneLoop{true, 4800, 24000};
        moved->zone.direction = PlayDirection::ping_pong;
        moved->zone.b_direction = PlayDirection::reverse; // issue #442: each its own
        moved->zone.tape.on = true;
        moved->zone.tape.length_seconds = 0.2;
        moved->zone.tape.rewind_seconds = 0.5;
        moved->zone.tape_b = moved->zone.tape; // issue #443
        engine.publish(std::move(moved));
        (void)pun::test::render_offline(engine, 12000, options());
        auto rev = ab_snapshot(0.5f, -24, 1.0, 0.5);
        rev->zone.direction = PlayDirection::reverse;
        rev->zone.b_direction = PlayDirection::ping_pong; // B without a loop: refused, plays forward
        engine.publish(std::move(rev));
        (void)pun::test::render_offline(engine, 12000, options());
        CHECK(log.total() == 0);
        CHECK(engine.voices().steals() > 0);
    } else {
        SUCCEED("guard compiled out in release builds");
    }
}

TEST_CASE("A/B: a take reloaded into B keeps its root set by hand; B's root is its own", "[ab][engine][library]")
{
    EngineConfig config = pun::test::manual_pitch_cache();
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    Engine engine(config);
    engine.prepare(rate, 128);
    const auto source = pun::test::sine_sample(220.0, rate, 0.5, 0.25);
    pun::engine::ReloadedTake take;
    take.source = source;
    take.root_by_hand = true;
    take.note = 50;
    REQUIRE(engine.expect_reloaded_take(take) != 0);
    auto s = ab_snapshot(0.5f);
    s->zone.b.sample = source;
    s->zone.b.source = source;
    engine.publish(std::move(s));
    const auto b = engine.key_status(SoundSlot::b);
    CHECK(b.keyed);
    CHECK(b.origin == pun::engine::RootOrigin::by_hand);
    CHECK(b.root_note == 50);
    CHECK_FALSE(engine.key_status(SoundSlot::a).keyed);
    // B by hand, then back to detected: A is never touched.
    REQUIRE(engine.nudge_root(+2, SoundSlot::b));
    CHECK(engine.key_status(SoundSlot::b).root_note == 52);
    REQUIRE(engine.analyze_key_next(SoundSlot::b));
    REQUIRE(engine.clear_root(SoundSlot::b));
    CHECK(engine.key_status(SoundSlot::b).root_note == 57);
    CHECK_FALSE(engine.set_root(60, 0.0, SoundSlot::a)); // A has no source
}
