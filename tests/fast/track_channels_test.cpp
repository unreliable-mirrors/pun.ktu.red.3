// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Track channels (issue #41, ADR 0060, 0066): every track renders its voices
// and its monitored input into its own stereo bus, which goes through Level,
// Pan and MUTE (smoothed) into MAIN; per-track and MAIN meters go out as
// events at a UI rate. At 0 dB, centred and not muted the mix is
// bit-identical to the mix before the buses.

#include "support/platform_hash.hpp"
#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/track_channel.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <vector>

using pun::engine::Command;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::Event;
using pun::engine::EventType;
using pun::engine::MeterEvent;
using pun::engine::ProjectSnapshot;
using pun::engine::TrackSource;

namespace {

constexpr double rate = 48000.0;
constexpr std::uint32_t block = 128;
constexpr std::uint32_t ramp = 960; // 20 ms at 48 kHz (EngineConfig::channel_smoothing_ms)
const float sqrt2 = std::sqrt(2.0f);

struct Stereo {
    std::vector<float> left;
    std::vector<float> right;
};

EngineConfig manual_config()
{
    EngineConfig config = pun::test::manual_pitch_cache({}, 12);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    return config;
}

// A DC sound: a root note (60) with no attack or release outputs exactly
// `value` on both sides from its first frame.
std::unique_ptr<ProjectSnapshot> dc_instrument(float value, float master_gain = 1.0f)
{
    return pun::test::sampler_snapshot(pun::test::dc_sample(value, 96000), 60, pun::test::instant_envelope(), 0.0,
                                       master_gain);
}

// Renders `blocks` blocks of stereo, appending to `out`; collects events.
void render(Engine& engine, Stereo& out, std::size_t blocks, std::vector<Event>* events = nullptr,
            const float* const* inputs = nullptr, std::uint32_t in_channels = 0)
{
    for (std::size_t b = 0; b < blocks; ++b) {
        const std::size_t at = out.left.size();
        out.left.resize(at + block);
        out.right.resize(at + block);
        float* outputs[] = {out.left.data() + at, out.right.data() + at};
        engine.render(inputs, in_channels, outputs, 2, block);
        Event e{};
        while (engine.pop_event(e)) {
            if (events != nullptr) {
                events->push_back(e);
            }
        }
    }
}

std::uint64_t fnv1a(const Stereo& s)
{
    std::uint64_t h = 1469598103934665603ull;
    for (const auto* v : {&s.left, &s.right}) {
        for (const float f : *v) {
            std::uint32_t bits = 0;
            std::memcpy(&bits, &f, 4);
            for (int b = 0; b < 4; ++b) {
                h ^= (bits >> (8 * b)) & 0xFFu;
                h *= 1099511628211ull;
            }
        }
    }
    return h;
}

// A scene with only the API from before the buses: several voices on track
// 0 (cached keys: sinc copies; an ADSR; notes on and off inside blocks), a
// monitored stereo input on track 3, master gain 0.8. `before` runs on the
// engine first (e.g. moves a channel and puts it back).
template <typename Before>
Stereo golden_scene(Before before)
{
    Engine engine(manual_config());
    engine.set_master_limit_on(false); // timing / bit-exact MAIN: no limiter delay (issue #51)
    engine.prepare(rate, block);
    pun::engine::AmpEnvelopeSettings amp;
    amp.attack_seconds = 0.005;
    amp.decay_seconds = 0.05;
    amp.sustain_level = 0.6f;
    amp.release_seconds = 0.03;
    engine.publish(0, pun::test::sampler_snapshot(pun::test::sine_sample(261.6, rate, 1.0, 0.4), 60, amp, 0.0, 0.8f));
    (void)pun::test::fill_pitch_cache(engine, {60, 64, 67, 71});
    REQUIRE(engine.set_track_source(3, TrackSource::stereo(0)));
    REQUIRE(engine.set_track_monitor(3, true));
    before(engine);

    const std::size_t frames = 188 * block;
    Stereo out{std::vector<float>(frames), std::vector<float>(frames)};
    std::vector<float> in_l(block);
    std::vector<float> in_r(block);
    std::uint32_t noise = 12345;
    Event e{};
    for (std::size_t pos = 0; pos < frames; pos += block) {
        const std::size_t b = pos / block;
        if (b == 1) {
            REQUIRE(engine.push_command(Command::make_note_on(60, 0.9f, 17)));
            REQUIRE(engine.push_command(Command::make_note_on(64, 0.7f, 40)));
        }
        if (b == 20) {
            REQUIRE(engine.push_command(Command::make_note_on(67, 0.8f, 3)));
        }
        if (b == 60) {
            REQUIRE(engine.push_command(Command::make_note_on(71, 1.0f, 99)));
            REQUIRE(engine.push_command(Command::make_note_off(64, 5)));
        }
        if (b == 120) {
            REQUIRE(engine.push_command(Command::make_note_off(60)));
            REQUIRE(engine.push_command(Command::make_note_off(67, 64)));
        }
        for (std::uint32_t i = 0; i < block; ++i) {
            noise = noise * 1664525u + 1013904223u;
            in_l[i] = 0.1f * std::sin(static_cast<float>(pos + i) * 0.0392f);
            in_r[i] = static_cast<float>(noise >> 8) / 16777216.0f * 0.05f - 0.025f;
        }
        const float* inputs[] = {in_l.data(), in_r.data()};
        float* outputs[] = {out.left.data() + pos, out.right.data() + pos};
        engine.render(inputs, 2, outputs, 2, block);
        while (engine.pop_event(e)) {
        }
    }
    return out;
}

std::vector<MeterEvent> meters_of(const std::vector<Event>& events, std::uint32_t channel)
{
    std::vector<MeterEvent> m;
    for (const Event& e : events) {
        if (e.type == EventType::meter && e.payload.meter.channel == channel && !e.payload.meter.is_fx_slot()) {
            m.push_back(e.payload.meter);
        }
    }
    return m;
}

} // namespace

TEST_CASE("track channels: the pan law is equal power with a unity centre", "[channels]")
{
    using pun::engine::pan_gains;
    const auto centre = pan_gains(0.0f);
    CHECK(centre.left == 1.0f); // exactly: the default mix stays bit-identical
    CHECK(centre.right == 1.0f);
    const auto left = pan_gains(-1.0f);
    CHECK(left.left == Catch::Approx(sqrt2)); // +3 dB on its side
    CHECK(left.right == Catch::Approx(0.0f).margin(1e-7));
    const auto right = pan_gains(1.0f);
    CHECK(right.left == Catch::Approx(0.0f).margin(1e-7));
    CHECK(right.right == Catch::Approx(sqrt2));
    const auto half = pan_gains(0.5f); // theta = 3 pi / 8
    CHECK(half.left == Catch::Approx(sqrt2 * std::cos(3.0 * 3.14159265358979 / 8.0)));
    CHECK(half.right == Catch::Approx(sqrt2 * std::sin(3.0 * 3.14159265358979 / 8.0)));
    float last_left = 10.0f;
    for (int i = -10; i <= 10; ++i) {
        const auto g = pan_gains(static_cast<float>(i) / 10.0f);
        CAPTURE(i);
        CHECK(g.left * g.left + g.right * g.right == Catch::Approx(2.0f)); // constant power
        CHECK(g.left <= last_left);                                       // moves one way
        last_left = g.left;
    }
    CHECK(pan_gains(3.0f).right == pan_gains(1.0f).right); // clamped
    CHECK(pan_gains(std::numeric_limits<float>::quiet_NaN()).left == 1.0f);
}

TEST_CASE("track channels: level is -inf to +6 dB, 0 dB exactly unity", "[channels]")
{
    using pun::engine::level_gain;
    CHECK(level_gain(0.0f) == 1.0f);
    CHECK(level_gain(-6.0206f) == Catch::Approx(0.5f).epsilon(1e-4));
    CHECK(level_gain(-20.0f) == Catch::Approx(0.1f));
    CHECK(level_gain(6.0f) == Catch::Approx(1.99526f).epsilon(1e-4));
    CHECK(level_gain(12.0f) == level_gain(6.0f)); // clamped
    CHECK(level_gain(-std::numeric_limits<float>::infinity()) == 0.0f);
    CHECK(level_gain(std::numeric_limits<float>::quiet_NaN()) == 0.0f);

    Engine engine(manual_config());
    CHECK(engine.set_track_level(3, 12.0f));
    CHECK(engine.track_channel(3).level_db == 6.0f);
    CHECK(engine.set_track_pan(3, -2.0f));
    CHECK(engine.track_channel(3).pan == -1.0f);
    CHECK(engine.set_track_mute(3, true));
    CHECK(engine.track_channel(3).mute);
    CHECK_FALSE(engine.set_track_level(3, std::numeric_limits<float>::quiet_NaN()));
    CHECK_FALSE(engine.set_track_level(engine.track_count(), 0.0f));
    CHECK_FALSE(engine.set_track_mute(engine.track_count(), true));
    CHECK(engine.track_channel(0).level_db == 0.0f);
    CHECK_FALSE(engine.track_channel(0).mute);
}

TEST_CASE("track channels: at 0 dB, centred, not muted the mix is bit-identical to the pre-bus mix",
          "[channels][engine]")
{
    // The hash of the same scene rendered at e1e7b1a, before the track
    // buses (voices straight into one mix, monitoring added to it).
    const Stereo plain = golden_scene([](Engine&) {});
    CHECK(fnv1a(plain) == pun::test::platform_hash(0x50150fd2596336ccull, 0x546358a53f83fa95ull, 0x5b0fbc921854bce0ull));

    // A channel moved and put back (and given time to settle) is exact again.
    const Stereo moved = golden_scene([](Engine& engine) {
        REQUIRE(engine.set_track_level(0, -12.0f));
        REQUIRE(engine.set_track_pan(0, 0.7f));
        REQUIRE(engine.set_track_mute(3, true));
        Stereo warm;
        render(engine, warm, 4);
        REQUIRE(engine.set_track_level(0, 0.0f));
        REQUIRE(engine.set_track_pan(0, 0.0f));
        REQUIRE(engine.set_track_mute(3, false));
        render(engine, warm, 12); // past the ramp
    });
    // Its first 16 blocks were rendered before the scene starts; the sine
    // input and notes run on the scene's own frames, so compare the whole.
    CHECK(fnv1a(moved) == fnv1a(plain));
}

TEST_CASE("track channels: level steps reach their gain after the ramp", "[channels][engine]")
{
    Engine engine(manual_config());
    engine.set_master_limit_on(false); // timing / bit-exact MAIN: no limiter delay (issue #51)
    engine.prepare(rate, block);
    engine.publish(0, dc_instrument(0.5f));
    REQUIRE(engine.push_command(Command::make_note_on(60, 1.0f)));
    Stereo out;
    render(engine, out, 2);
    CHECK(out.left.back() == 0.5f);

    for (const float db : {-12.0f, -6.0f, 0.0f, 3.0f, 6.0f, 9.0f, -40.0f}) {
        CAPTURE(db);
        REQUIRE(engine.set_track_level(0, db));
        out = {};
        render(engine, out, ramp / block + 2);
        const float expected = 0.5f * pun::engine::level_gain(db);
        CHECK(out.left.back() == Catch::Approx(expected).epsilon(1e-6));
        CHECK(out.right.back() == Catch::Approx(expected).epsilon(1e-6));
        // No step larger than the ramp's per-frame step.
        for (std::size_t i = 1; i < out.left.size(); ++i) {
            CHECK(std::fabs(out.left[i] - out.left[i - 1]) <= 1.3f / static_cast<float>(ramp) + 1e-6f);
        }
    }
    REQUIRE(engine.set_track_level(0, -std::numeric_limits<float>::infinity()));
    out = {};
    render(engine, out, ramp / block + 2);
    CHECK(out.left.back() == 0.0f);
    CHECK(out.right.back() == 0.0f);
    REQUIRE(engine.set_track_level(0, 0.0f));
    out = {};
    render(engine, out, ramp / block + 2);
    CHECK(out.left.back() == 0.5f); // back to exactly unity
}

TEST_CASE("track channels: pan follows the law on each side", "[channels][engine]")
{
    Engine engine(manual_config());
    engine.prepare(rate, block);
    engine.publish(0, dc_instrument(0.5f));
    REQUIRE(engine.push_command(Command::make_note_on(60, 1.0f)));
    for (const float pan : {-1.0f, -0.5f, 0.25f, 1.0f, 0.0f}) {
        CAPTURE(pan);
        REQUIRE(engine.set_track_pan(0, pan));
        Stereo out;
        render(engine, out, ramp / block + 2);
        const auto g = pun::engine::pan_gains(pan);
        CHECK(out.left.back() == Catch::Approx(0.5f * g.left).margin(1e-7));
        CHECK(out.right.back() == Catch::Approx(0.5f * g.right).margin(1e-7));
    }
}

TEST_CASE("track channels: MUTE fades out and in without a click", "[channels][engine]")
{
    Engine engine(manual_config());
    engine.set_master_limit_on(false); // timing / bit-exact MAIN: no limiter delay (issue #51)
    engine.prepare(rate, block);
    engine.publish(0, dc_instrument(0.5f));
    REQUIRE(engine.push_command(Command::make_note_on(60, 1.0f)));
    Stereo out;
    render(engine, out, 2);

    REQUIRE(engine.set_track_mute(0, true));
    out = {};
    render(engine, out, 10);
    const float max_step = 0.5f / static_cast<float>(ramp) * 1.001f;
    CHECK(out.left.front() > 0.49f); // a fade, not a cut
    for (std::size_t i = 1; i < out.left.size(); ++i) {
        CAPTURE(i);
        CHECK(out.left[i] <= out.left[i - 1]);
        CHECK(out.left[i - 1] - out.left[i] <= max_step);
    }
    CHECK(out.left[ramp - 1] == 0.0f); // silent after 20 ms
    CHECK(out.left.back() == 0.0f);
    CHECK(out.right.back() == 0.0f);

    REQUIRE(engine.set_track_mute(0, false));
    out = {};
    render(engine, out, 10);
    CHECK(out.left.front() < 0.01f);
    for (std::size_t i = 1; i < out.left.size(); ++i) {
        CHECK(out.left[i] >= out.left[i - 1]);
        CHECK(out.left[i] - out.left[i - 1] <= max_step);
    }
    CHECK(out.left.back() == 0.5f);

    // Muted again and un-muted halfway: it turns round where it is.
    REQUIRE(engine.set_track_mute(0, true));
    out = {};
    render(engine, out, 4); // 512 frames: about half way down
    const float mid = out.left.back();
    CHECK(mid > 0.1f);
    CHECK(mid < 0.4f);
    REQUIRE(engine.set_track_mute(0, false));
    render(engine, out, 10);
    for (std::size_t i = 1; i < out.left.size(); ++i) {
        CHECK(std::fabs(out.left[i] - out.left[i - 1]) <= max_step);
    }
    CHECK(out.left.back() == 0.5f);
}

TEST_CASE("track channels: each track is its own bus; monitored input goes through its track", "[channels][engine]")
{
    Engine engine(manual_config());
    engine.prepare(rate, block);
    engine.publish(0, dc_instrument(0.25f));
    engine.publish(1, dc_instrument(0.125f));
    REQUIRE(engine.set_track_source(2, TrackSource::mono(0)));
    REQUIRE(engine.set_track_monitor(2, true));
    std::vector<float> input(block, 0.0625f);
    const float* inputs[] = {input.data()};
    REQUIRE(engine.push_command(Command::make_note_on(60, 1.0f, 0, 0)));
    REQUIRE(engine.push_command(Command::make_note_on(60, 1.0f, 0, 1)));
    const std::size_t settle = ramp / block + 2;

    Stereo out;
    render(engine, out, 2, nullptr, inputs, 1);
    CHECK(out.left.back() == 0.25f + 0.125f + 0.0625f);

    SECTION("muting one track leaves the others")
    {
        REQUIRE(engine.set_track_mute(1, true));
        out = {};
        render(engine, out, settle, nullptr, inputs, 1);
        CHECK(out.left.back() == 0.25f + 0.0625f);
        REQUIRE(engine.set_track_mute(2, true)); // the monitored input is muted with its track
        out = {};
        render(engine, out, settle, nullptr, inputs, 1);
        CHECK(out.left.back() == 0.25f);
        CHECK(out.right.back() == 0.25f);
    }
    SECTION("level and pan apply to the monitored input too")
    {
        REQUIRE(engine.set_track_pan(2, 1.0f));
        REQUIRE(engine.set_track_level(2, -6.0f));
        REQUIRE(engine.set_track_level(0, -std::numeric_limits<float>::infinity()));
        out = {};
        render(engine, out, settle, nullptr, inputs, 1);
        const float in = 0.0625f * pun::engine::level_gain(-6.0f) * sqrt2;
        CHECK(out.left.back() == Catch::Approx(0.125f).margin(1e-6));
        CHECK(out.right.back() == Catch::Approx(0.125f + in).margin(1e-6));
    }
    SECTION("a master track records MAIN after the channels")
    {
        REQUIRE(engine.set_track_source(5, TrackSource::master()));
        REQUIRE(engine.set_track_mute(0, true));
        out = {};
        render(engine, out, settle, nullptr, inputs, 1);
        const auto status = engine.track_status(5);
        REQUIRE(status.buffer != nullptr);
        std::vector<float> l(1);
        std::vector<float> r(1);
        float* data[] = {l.data(), r.data()};
        REQUIRE(status.buffer->read(status.buffer->written() - 1, 1, data));
        CHECK(l[0] == out.left.back());
        CHECK(l[0] == 0.125f + 0.0625f);
    }
}

TEST_CASE("track channels: meters post the peak per side at a UI rate", "[channels][engine]")
{
    Engine engine(manual_config());
    engine.prepare(rate, block);
    engine.publish(0, dc_instrument(0.5f, 0.5f)); // master gain 0.5
    engine.publish(1, dc_instrument(0.25f, 0.5f));
    REQUIRE(engine.set_track_level(0, -6.0f));
    REQUIRE(engine.set_track_pan(1, -1.0f));
    REQUIRE(engine.push_command(Command::make_note_on(60, 1.0f, 0, 0)));
    REQUIRE(engine.push_command(Command::make_note_on(60, 1.0f, 0, 1)));
    std::vector<Event> events;
    Stereo out;
    render(engine, out, 375, &events); // 1 s

    const auto t0 = meters_of(events, 0);
    const auto t1 = meters_of(events, 1);
    const auto main = meters_of(events, MeterEvent::main_channel);
    CHECK(t0.size() >= 29); // 30 Hz
    CHECK(t0.size() <= 31);
    CHECK(t1.size() == t0.size());
    CHECK(main.size() == t0.size());
    CHECK(meters_of(events, 2).empty()); // silent tracks post nothing
    const float g0 = 0.5f * pun::engine::level_gain(-6.0f);
    CHECK(t0.back().left == Catch::Approx(g0));
    CHECK(t0.back().right == Catch::Approx(g0));
    CHECK(t1.back().left == Catch::Approx(0.25f * sqrt2));
    CHECK(t1.back().right == Catch::Approx(0.0f).margin(1e-7));
    CHECK(main.back().left == Catch::Approx((g0 + 0.25f * sqrt2) * 0.5f)); // after the master gain
    CHECK(main.back().right == Catch::Approx(g0 * 0.5f));
    CHECK(main.back().is_main());

    // A track falls silent: one 0 / 0, then nothing.
    REQUIRE(engine.push_command(Command::make_note_off(60, 0, 1)));
    events.clear();
    render(engine, out, 375, &events);
    // (The note off falls in a window of its own, or at the end of the
    // window before, which then still had sound.)
    const auto quiet = meters_of(events, 1);
    REQUIRE(!quiet.empty());
    CHECK(quiet.size() <= 2);
    CHECK(quiet.back().left == 0.0f);
    CHECK(quiet.back().right == 0.0f);
    if (quiet.size() == 2) {
        CHECK(quiet.front().left > 0.0f);
    }
    CHECK(meters_of(events, 0).size() >= 29); // track 0 still sounds
}

TEST_CASE("track channels: 16 tracks with moving channels don't allocate or lock on the audio thread",
          "[channels][engine][realtime][rt-guard]")
{
    if constexpr (pun::engine::audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        EngineConfig config = manual_config();
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        engine.prepare(rate, block);
        REQUIRE(engine.track_count() == 16);
        for (std::size_t t = 0; t < engine.track_count(); ++t) {
            engine.publish(t, dc_instrument(0.01f * static_cast<float>(t + 1)));
            REQUIRE(engine.push_command(Command::make_note_on(60, 1.0f, 0, static_cast<std::uint8_t>(t))));
        }
        REQUIRE(engine.set_track_source(3, TrackSource::stereo(0)));
        REQUIRE(engine.set_track_monitor(3, true));
        std::vector<float> in(block, 0.01f);
        const float* inputs[] = {in.data(), in.data()};
        std::vector<Event> events;
        Stereo out;
        for (int round = 0; round < 40; ++round) {
            for (std::size_t t = 0; t < engine.track_count(); ++t) {
                const float x = static_cast<float>((round * 7 + static_cast<int>(t) * 3) % 13) / 12.0f;
                REQUIRE(engine.set_track_level(t, -24.0f + 30.0f * x));
                REQUIRE(engine.set_track_pan(t, 2.0f * x - 1.0f));
                REQUIRE(engine.set_track_mute(t, (round + static_cast<int>(t)) % 5 == 0));
            }
            render(engine, out, 3, &events, inputs, 2);
        }
        CHECK(log.total() == 0);
        CHECK(engine.dropped_events() == 0);
        CHECK_FALSE(meters_of(events, 15).empty());
    } else {
        SUCCEED("guard compiled out in release builds");
    }
}
