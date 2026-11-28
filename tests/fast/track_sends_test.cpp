// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Sends A and B and the two return buses (issue #48, ADR 0060, 0066): per
// track, two sends (A to the DELAY return, B to the REVERB return), each an
// amount in dB (-inf to +6, smoothed) tapping POST (after Level, Pan and
// MUTE; the default) or PRE (after the track compressor, before Level and
// Pan). MUTE cuts both, PRE included. The returns are pass-through for now,
// each x its Return level into MAIN before the master gain.
//
// The returns are heard in MAIN, so the tests read MAIN: a PRE send with the
// track's Level at -inf is the return alone; a POST send adds `gain` x the
// channel's output.

#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/track_channel.hpp>
#include <pun/engine/track_send.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <vector>

using pun::engine::Command;
using pun::engine::CompParam;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::Event;
using pun::engine::EventType;
using pun::engine::level_gain;
using pun::engine::MeterEvent;
using pun::engine::pan_gains;
using pun::engine::ProjectSnapshot;
using pun::engine::SendTap;
using pun::engine::TrackSends;

namespace {

constexpr double rate = 48000.0;
constexpr std::uint32_t block = 128;
constexpr std::uint32_t ramp = 960; // 20 ms at 48 kHz (EngineConfig::channel_smoothing_ms)
constexpr std::size_t settle = ramp / block + 2;
constexpr float inf = std::numeric_limits<float>::infinity();
constexpr std::size_t send_a = 0;
constexpr std::size_t send_b = 1;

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

// A DC sound: exactly `value` on both sides from the note's first frame.
std::unique_ptr<ProjectSnapshot> dc_instrument(float value, float master_gain = 1.0f)
{
    return pun::test::sampler_snapshot(pun::test::dc_sample(value, 96000), 60, pun::test::instant_envelope(), 0.0,
                                       master_gain);
}

void render(Engine& engine, Stereo& out, std::size_t blocks, std::vector<Event>* events = nullptr)
{
    for (std::size_t b = 0; b < blocks; ++b) {
        const std::size_t at = out.left.size();
        out.left.resize(at + block);
        out.right.resize(at + block);
        float* outputs[] = {out.left.data() + at, out.right.data() + at};
        engine.render(nullptr, 0, outputs, 2, block);
        Event e{};
        while (engine.pop_event(e)) {
            if (events != nullptr) {
                events->push_back(e);
            }
        }
    }
}

// Renders until every ramp has landed; returns the last frame.
Stereo settled(Engine& engine)
{
    Stereo out;
    render(engine, out, settle);
    return out;
}

// One DC track (track 0, 0.5) sounding; `setup` runs before prepare(), so
// the channel, the sends and the returns start at their settings.
template <typename Setup>
std::unique_ptr<Engine> dc_engine(Setup setup, float value = 0.5f)
{
    auto engine = std::make_unique<Engine>(manual_config());
    engine->set_return_delay_on(false); // the returns as pass-through (the DELAY: return_delay_test)
    engine->set_return_reverb_on(false); // ... and the REVERB (return_reverb_test)
    engine->set_master_limit_on(false); // timing / bit-exact MAIN: no limiter delay (issue #51)
    setup(*engine);
    engine->prepare(rate, block);
    engine->publish(0, dc_instrument(value));
    REQUIRE(engine->push_command(Command::make_note_on(60, 1.0f)));
    return engine;
}

std::vector<MeterEvent> meters_of(const std::vector<Event>& events, std::uint32_t channel)
{
    std::vector<MeterEvent> m;
    for (const Event& e : events) {
        if (e.type == EventType::meter && e.payload.meter.channel == channel && !e.payload.meter.is_fx_slot() &&
            !e.payload.meter.is_compressor_gr()) {
            m.push_back(e.payload.meter);
        }
    }
    return m;
}

float max_step(const std::vector<float>& v)
{
    float m = 0.0f;
    for (std::size_t i = 1; i < v.size(); ++i) {
        m = std::max(m, std::fabs(v[i] - v[i - 1]));
    }
    return m;
}

} // namespace

TEST_CASE("sends: amounts are -inf to +6 dB, POST by default; the API refuses what is out of range", "[sends]")
{
    TrackSends s;
    for (std::size_t i = 0; i < pun::engine::send_count; ++i) {
        CHECK(s.amount_db(i) == -inf); // off
        CHECK(s.tap(i) == SendTap::post);
    }
    CHECK(s.set_amount_db(send_a, -12.0f));
    CHECK(s.amount_db(send_a) == -12.0f);
    CHECK(s.set_amount_db(send_b, 20.0f));
    CHECK(s.amount_db(send_b) == 6.0f); // clamped
    CHECK(s.set_amount_db(send_b, -inf));
    CHECK(s.amount_db(send_b) == -inf);
    CHECK_FALSE(s.set_amount_db(send_a, std::numeric_limits<float>::quiet_NaN()));
    CHECK(s.amount_db(send_a) == -12.0f);
    CHECK_FALSE(s.set_amount_db(2, 0.0f));
    CHECK(s.set_tap(send_a, SendTap::pre));
    CHECK(s.tap(send_a) == SendTap::pre);
    CHECK_FALSE(s.set_tap(2, SendTap::pre));
    CHECK_FALSE(s.set_tap(send_a, static_cast<SendTap>(7)));

    Engine engine(manual_config());
    CHECK(engine.set_track_send(15, send_b, -3.0f));
    CHECK(engine.track_sends(15).amount_db[send_b] == -3.0f);
    CHECK(engine.set_track_send_tap(15, send_b, SendTap::pre));
    CHECK(engine.track_sends(15).tap[send_b] == SendTap::pre);
    CHECK_FALSE(engine.set_track_send(16, send_a, 0.0f));
    CHECK_FALSE(engine.set_track_send(0, 2, 0.0f));
    CHECK_FALSE(engine.set_track_send(0, send_a, std::numeric_limits<float>::quiet_NaN()));
    CHECK_FALSE(engine.set_track_send_tap(16, send_a, SendTap::pre));
    CHECK(engine.track_sends(16).amount_db[send_a] == -inf);
    CHECK(engine.return_level(0) == 0.0f); // the returns default to 0 dB
    CHECK(engine.set_return_level(1, 9.0f));
    CHECK(engine.return_level(1) == 6.0f);
    CHECK(engine.set_return_level(0, -inf));
    CHECK(engine.return_level(0) == -inf);
    CHECK_FALSE(engine.set_return_level(2, 0.0f));
    CHECK_FALSE(engine.set_return_level(0, std::numeric_limits<float>::quiet_NaN()));
}

TEST_CASE("sends: at -inf a send is not run; settled gains land exactly", "[sends]")
{
    TrackSends s;
    s.prepare(ramp);
    s.begin_block(false);
    CHECK_FALSE(s.active(SendTap::pre)); // nothing to do at the default
    CHECK_FALSE(s.active(SendTap::post));

    REQUIRE(s.set_amount_db(send_a, 0.0f));
    s.begin_block(false);
    CHECK(s.active(SendTap::post)); // ramping up
    CHECK_FALSE(s.active(SendTap::pre));
    s.skip(ramp);
    CHECK(s.gain(send_a, SendTap::post) == 1.0f); // exactly unity

    REQUIRE(s.set_amount_db(send_a, -inf));
    s.begin_block(false);
    CHECK(s.active(SendTap::post)); // ramping down
    s.skip(ramp - 1);
    CHECK(s.active(SendTap::post));
    s.skip(1);
    CHECK(s.gain(send_a, SendTap::post) == 0.0f);
    CHECK_FALSE(s.active(SendTap::post)); // off again: not run

    // MUTE cuts PRE at the send (POST is cut by the channel it taps); held
    // (CUE, issue #52) cuts both.
    REQUIRE(s.set_amount_db(send_a, 0.0f));
    REQUIRE(s.set_amount_db(send_b, 0.0f));
    REQUIRE(s.set_tap(send_b, SendTap::pre));
    s.begin_block(false);
    s.skip(ramp);
    CHECK(s.gain(send_a, SendTap::post) == 1.0f);
    CHECK(s.gain(send_b, SendTap::pre) == 1.0f);
    s.begin_block(true);
    s.skip(ramp);
    CHECK(s.gain(send_a, SendTap::post) == 1.0f);
    CHECK(s.gain(send_b, SendTap::pre) == 0.0f);
    s.begin_block(false, true);
    s.skip(ramp);
    CHECK(s.gain(send_a, SendTap::post) == 0.0f);
    CHECK(s.gain(send_b, SendTap::pre) == 0.0f);
    CHECK_FALSE(s.active(SendTap::pre));
    CHECK_FALSE(s.active(SendTap::post));
    s.begin_block(false, false);
    s.skip(ramp);
    CHECK(s.gain(send_a, SendTap::post) == 1.0f);
    CHECK(s.gain(send_b, SendTap::pre) == 1.0f);
}

TEST_CASE("sends: with every send off, or a send into a return at -inf, the mix is bit-identical", "[sends][engine]")
{
    const auto plain = dc_engine([](Engine& e) {
        REQUIRE(e.set_track_level(0, -7.0f));
        REQUIRE(e.set_track_pan(0, 0.3f));
    });
    const auto sending = dc_engine([](Engine& e) {
        REQUIRE(e.set_track_level(0, -7.0f));
        REQUIRE(e.set_track_pan(0, 0.3f));
        REQUIRE(e.set_track_send(0, send_a, 0.0f)); // POST: the channel's gain applied in place
        REQUIRE(e.set_track_send(0, send_b, -3.0f));
        REQUIRE(e.set_return_level(0, -inf));
        REQUIRE(e.set_return_level(1, -inf));
    });
    Stereo a;
    Stereo b;
    render(*plain, a, 40);
    render(*sending, b, 40);
    CHECK(a.left == b.left);
    CHECK(a.right == b.right);
    CHECK(a.left.back() != 0.0f);
}

TEST_CASE("sends: POST sends the channel's output (after Level and Pan) x its amount", "[sends][engine]")
{
    const float level_db = -6.0f;
    const float pan = -0.5f;
    const auto engine = dc_engine([&](Engine& e) {
        REQUIRE(e.set_track_level(0, level_db));
        REQUIRE(e.set_track_pan(0, pan));
    });
    const pun::engine::PanGains p = pan_gains(pan);
    const float post_l = 0.5f * level_gain(level_db) * p.left;
    const float post_r = 0.5f * level_gain(level_db) * p.right;
    Stereo out = settled(*engine);
    CHECK(out.left.back() == Catch::Approx(post_l));

    for (const float db : {0.0f, -10.0f, 6.0f, -30.0f}) {
        CAPTURE(db);
        REQUIRE(engine->set_track_send(0, send_a, db));
        out = settled(*engine);
        CHECK(out.left.back() == Catch::Approx(post_l * (1.0f + level_gain(db))).epsilon(1e-6));
        CHECK(out.right.back() == Catch::Approx(post_r * (1.0f + level_gain(db))).epsilon(1e-6));
    }
    // Both sends into their returns at once, and Return levels.
    REQUIRE(engine->set_track_send(0, send_a, -6.0f));
    REQUIRE(engine->set_track_send(0, send_b, -12.0f));
    REQUIRE(engine->set_return_level(0, 3.0f));
    REQUIRE(engine->set_return_level(1, -6.0f));
    out = settled(*engine);
    const float sum = 1.0f + level_gain(-6.0f) * level_gain(3.0f) + level_gain(-12.0f) * level_gain(-6.0f);
    CHECK(out.left.back() == Catch::Approx(post_l * sum).epsilon(1e-6));
    CHECK(out.right.back() == Catch::Approx(post_r * sum).epsilon(1e-6));
}

TEST_CASE("sends: PRE taps before Level and Pan, after the compressor", "[sends][engine]")
{
    // The track's Level at -inf and a hard pan: MAIN is the PRE send alone,
    // centred and at its own amount.
    const auto engine = dc_engine([](Engine& e) {
        REQUIRE(e.set_track_level(0, -inf));
        REQUIRE(e.set_track_pan(0, -1.0f));
        REQUIRE(e.set_track_send_tap(0, send_b, SendTap::pre));
    });
    Stereo out = settled(*engine);
    CHECK(out.left.back() == 0.0f);
    REQUIRE(engine->set_track_send(0, send_b, -6.0f));
    out = settled(*engine);
    CHECK(out.left.back() == Catch::Approx(0.5f * level_gain(-6.0f)).epsilon(1e-6));
    CHECK(out.right.back() == Catch::Approx(0.5f * level_gain(-6.0f)).epsilon(1e-6));

    // The same send POST is cut with the track's Level.
    REQUIRE(engine->set_track_send_tap(0, send_b, SendTap::post));
    out = settled(*engine);
    CHECK(out.left.back() == 0.0f);
    CHECK(out.right.back() == 0.0f);

    // PRE again, with the compressor ON: 0.5 (-6.02 dBFS) at threshold -20,
    // ratio 4, hard knee is 14.02 dB over, reduced by 10.52 dB; the send
    // carries the reduction.
    REQUIRE(engine->set_track_send_tap(0, send_b, SendTap::pre));
    REQUIRE(engine->set_track_comp_param(0, CompParam::threshold, -20.0f));
    REQUIRE(engine->set_track_comp_param(0, CompParam::ratio, 4.0f));
    REQUIRE(engine->set_track_comp_param(0, CompParam::knee, 0.0f));
    REQUIRE(engine->set_track_comp_param(0, CompParam::attack, 1.0f));
    REQUIRE(engine->set_track_comp_on(0, true));
    out = {};
    render(*engine, out, 100);
    const double over = 20.0 * std::log10(0.5) + 20.0;
    const double gr = over * (1.0 - 1.0 / 4.0);
    const auto expected = static_cast<float>(0.5 * std::pow(10.0, -gr / 20.0)) * level_gain(-6.0f);
    CHECK(out.left.back() == Catch::Approx(expected).epsilon(1e-4));
    CHECK(out.right.back() == Catch::Approx(expected).epsilon(1e-4));
}

TEST_CASE("sends: the Return level scales its return only", "[sends][engine]")
{
    const auto engine = dc_engine([](Engine& e) {
        REQUIRE(e.set_track_level(0, -inf));
        REQUIRE(e.set_track_send_tap(0, send_a, SendTap::pre));
        REQUIRE(e.set_track_send_tap(0, send_b, SendTap::pre));
        REQUIRE(e.set_track_send(0, send_a, 0.0f));
        REQUIRE(e.set_return_level(1, -inf));
    });
    Stereo out = settled(*engine);
    CHECK(out.left.back() == 0.5f); // return A at 0 dB: exactly the bus
    REQUIRE(engine->set_return_level(0, -12.0f));
    out = settled(*engine);
    CHECK(out.left.back() == Catch::Approx(0.5f * level_gain(-12.0f)).epsilon(1e-6));
    CHECK(max_step(out.left) <= 0.5f / static_cast<float>(ramp) * 1.01f); // ramped
    REQUIRE(engine->set_track_send(0, send_b, 0.0f)); // into return B, at -inf
    out = settled(*engine);
    CHECK(out.left.back() == Catch::Approx(0.5f * level_gain(-12.0f)).epsilon(1e-6));
    REQUIRE(engine->set_return_level(1, 0.0f));
    out = settled(*engine);
    CHECK(out.left.back() == Catch::Approx(0.5f * (1.0f + level_gain(-12.0f))).epsilon(1e-6));
}

TEST_CASE("sends: MUTE cuts both sends, PRE included, without a click", "[sends][engine]")
{
    const auto engine = dc_engine([](Engine& e) {
        REQUIRE(e.set_track_send_tap(0, send_a, SendTap::pre));
        REQUIRE(e.set_track_send(0, send_a, 0.0f));
        REQUIRE(e.set_track_send(0, send_b, 0.0f)); // POST
    });
    Stereo out = settled(*engine);
    CHECK(out.left.back() == Catch::Approx(1.5f)); // the track, PRE A and POST B

    REQUIRE(engine->set_track_mute(0, true));
    out = {};
    render(*engine, out, 10);
    CHECK(out.left.front() > 1.4f); // a fade, not a cut
    for (std::size_t i = 1; i < out.left.size(); ++i) {
        CHECK(out.left[i] <= out.left[i - 1]);
    }
    CHECK(max_step(out.left) <= 1.5f / static_cast<float>(ramp) * 1.01f);
    CHECK(out.left[ramp - 1] == 0.0f); // silent after 20 ms: the PRE send too
    CHECK(out.left.back() == 0.0f);
    CHECK(out.right.back() == 0.0f);
    CHECK(engine->track_send(0)->gain(send_a, SendTap::pre) == 0.0f);  // PRE: cut at the send
    CHECK(engine->track_send(0)->gain(send_b, SendTap::post) == 1.0f); // POST: cut by the channel it taps

    // A PRE send stays cut while muted, even moved.
    REQUIRE(engine->set_track_send(0, send_a, 6.0f));
    out = settled(*engine);
    CHECK(out.left.back() == 0.0f);

    REQUIRE(engine->set_track_mute(0, false));
    out = {};
    render(*engine, out, 10);
    for (std::size_t i = 1; i < out.left.size(); ++i) {
        CHECK(out.left[i] >= out.left[i - 1]);
    }
    CHECK(out.left.back() == Catch::Approx(0.5f * (1.0f + level_gain(6.0f) + 1.0f)).epsilon(1e-6));
}

TEST_CASE("sends: amount moves and a PRE / POST switch are smoothed", "[sends][engine]")
{
    const auto engine = dc_engine([](Engine& e) { REQUIRE(e.set_track_level(0, -12.0f)); });
    const float post = 0.5f * level_gain(-12.0f);
    REQUIRE(engine->set_track_send(0, send_a, 0.0f));
    Stereo out = settled(*engine);
    CHECK(out.left.back() == Catch::Approx(2.0f * post).epsilon(1e-6));
    CHECK(max_step(out.left) <= post / static_cast<float>(ramp) * 1.01f);

    // POST to PRE: the send crossfades from the post-fader signal to the
    // bus (0.5) over the ramp.
    REQUIRE(engine->set_track_send_tap(0, send_a, SendTap::pre));
    out = {};
    render(*engine, out, settle);
    CHECK(out.left.front() < 2.0f * post + 0.01f);
    CHECK(out.left.back() == Catch::Approx(post + 0.5f).epsilon(1e-6));
    CHECK(max_step(out.left) <= (0.5f - post) / static_cast<float>(ramp) * 1.01f);
    for (std::size_t i = 1; i < out.left.size(); ++i) {
        CHECK(out.left[i] >= out.left[i - 1] - 1e-7f);
    }
    // And back.
    REQUIRE(engine->set_track_send_tap(0, send_a, SendTap::post));
    out = settled(*engine);
    CHECK(out.left.back() == Catch::Approx(2.0f * post).epsilon(1e-6));
    CHECK(max_step(out.left) <= (0.5f - post) / static_cast<float>(ramp) * 1.01f);
    CHECK(engine->track_send(0)->gain(send_a, SendTap::pre) == 0.0f);
}

TEST_CASE("sends: the returns post meters after their Return level", "[sends][engine]")
{
    const auto engine = dc_engine([](Engine& e) {
        REQUIRE(e.set_track_level(0, -inf));
        REQUIRE(e.set_track_send_tap(0, send_b, SendTap::pre));
        REQUIRE(e.set_track_send(0, send_b, 0.0f));
        REQUIRE(e.set_return_level(1, -6.0f));
    });
    std::vector<Event> events;
    Stereo out;
    render(*engine, out, 375, &events); // 1 s
    CHECK(MeterEvent::return_channel(0) == MeterEvent::return_a_channel);
    CHECK(MeterEvent::return_channel(1) == MeterEvent::return_b_channel);
    const auto b = meters_of(events, MeterEvent::return_b_channel);
    CHECK(b.size() >= 29); // 30 Hz
    CHECK(b.size() <= 31);
    CHECK(b.back().is_return());
    CHECK_FALSE(b.back().is_main());
    CHECK(b.back().return_index() == 1);
    CHECK(b.back().left == Catch::Approx(0.5f * level_gain(-6.0f)));
    CHECK(b.back().right == Catch::Approx(0.5f * level_gain(-6.0f)));
    CHECK(meters_of(events, MeterEvent::return_a_channel).empty()); // a silent return posts nothing
    const auto main = meters_of(events, MeterEvent::main_channel);
    REQUIRE(!main.empty());
    CHECK(main.back().left == Catch::Approx(b.back().left));

    // The send off: return B posts one 0 / 0, then nothing.
    REQUIRE(engine->set_track_send(0, send_b, -inf));
    events.clear();
    render(*engine, out, 375, &events);
    const auto quiet = meters_of(events, MeterEvent::return_b_channel);
    REQUIRE(!quiet.empty());
    CHECK(quiet.size() <= 3);
    CHECK(quiet.back().left == 0.0f);
}

TEST_CASE("sends: 16 tracks with both sends moving don't allocate or lock on the audio thread",
          "[sends][engine][realtime][rt-guard]")
{
    if constexpr (pun::engine::audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        EngineConfig config = manual_config();
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        // Return A's DELAY on (the default), short enough to sound within the run.
        REQUIRE(engine.set_return_delay_param(pun::engine::DelayParam::time_mode, 1.0f));
        REQUIRE(engine.set_return_delay_param(pun::engine::DelayParam::free_ms, 5.0f));
        engine.prepare(rate, block);
        REQUIRE(engine.track_count() == 16);
        for (std::size_t t = 0; t < engine.track_count(); ++t) {
            engine.publish(t, dc_instrument(0.01f * static_cast<float>(t + 1)));
            REQUIRE(engine.push_command(Command::make_note_on(60, 1.0f, 0, static_cast<std::uint8_t>(t))));
            REQUIRE(engine.set_track_comp_on(t, t % 2 == 0));
        }
        std::vector<Event> events;
        Stereo out;
        for (int round = 0; round < 40; ++round) {
            for (std::size_t t = 0; t < engine.track_count(); ++t) {
                const int k = round * 7 + static_cast<int>(t) * 3;
                REQUIRE(engine.set_track_send(t, send_a, k % 9 == 0 ? -inf : -30.0f + static_cast<float>(k % 36)));
                REQUIRE(engine.set_track_send(t, send_b, k % 7 == 0 ? -inf : -24.0f + static_cast<float>(k % 30)));
                REQUIRE(engine.set_track_send_tap(t, send_a, k % 4 == 0 ? SendTap::pre : SendTap::post));
                REQUIRE(engine.set_track_send_tap(t, send_b, k % 3 == 0 ? SendTap::pre : SendTap::post));
                REQUIRE(engine.set_track_mute(t, (round + static_cast<int>(t)) % 5 == 0));
                REQUIRE(engine.set_track_level(t, -20.0f + static_cast<float>(k % 26)));
            }
            REQUIRE(engine.set_return_level(0, -static_cast<float>(round % 13)));
            REQUIRE(engine.set_return_level(1, round % 11 == 0 ? -inf : 0.0f));
            render(engine, out, 3, &events);
        }
        for (const float v : out.left) {
            REQUIRE(std::isfinite(v));
        }
        CHECK(log.total() == 0);
        CHECK(engine.dropped_events() == 0);
        CHECK_FALSE(meters_of(events, MeterEvent::return_a_channel).empty());
    } else {
        SUCCEED("guard compiled out in release builds");
    }
}
