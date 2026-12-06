// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// PANIC (issue #53, ADR 0066, 0070): PANIC sends a note off to every voice
// on every track (each goes into its release; the clips play on, their
// sounding notes released); PANIC HOLD also silences the tracks for a
// moment, cuts the voices, clears the DELAY and REVERB tails, resets the FX
// state and every gain reduction, click-free. Neither stops the transport.
// Both are mappable actions (Esc Esc by default).

#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/amp_envelope.hpp>
#include <pun/engine/clip.hpp>
#include <pun/engine/delay_effect.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/input_mapping.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <vector>

using pun::engine::ActionType;
using pun::engine::AmpEnvelope;
using pun::engine::AmpEnvelopeSettings;
using pun::engine::ClipContents;
using pun::engine::ClipNote;
using pun::engine::Command;
using pun::engine::CommandType;
using pun::engine::CompParam;
using pun::engine::ControlEvent;
using pun::engine::DelayEffect;
using pun::engine::EffectType;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::Event;
using pun::engine::InputMapper;
using pun::engine::Mapping;
using pun::engine::TransportAction;

namespace {

constexpr double rate = 48000.0;
constexpr std::uint32_t block = 128;

EngineConfig manual_config()
{
    EngineConfig config = pun::test::manual_pitch_cache({}, 12);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    return config;
}

AmpEnvelopeSettings release_envelope(double release_seconds)
{
    AmpEnvelopeSettings e = pun::test::instant_envelope();
    e.release_seconds = release_seconds;
    return e;
}

// Renders `blocks` blocks of MAIN (left) onto `out`; events are dropped.
void render(Engine& engine, std::vector<float>& out, std::size_t blocks)
{
    std::vector<float> right(block);
    for (std::size_t b = 0; b < blocks; ++b) {
        const std::size_t at = out.size();
        out.resize(at + block);
        float* outputs[2] = {out.data() + at, right.data()};
        engine.render(nullptr, 0, outputs, 2, block);
        Event e{};
        while (engine.pop_event(e)) {
        }
    }
}

std::size_t blocks_for(double seconds)
{
    return static_cast<std::size_t>(std::ceil(seconds * rate / block));
}

float max_step(const std::vector<float>& v, std::size_t from, std::size_t to)
{
    float m = 0.0f;
    for (std::size_t i = std::max<std::size_t>(from, 1); i < to && i < v.size(); ++i) {
        m = std::max(m, std::fabs(v[i] - v[i - 1]));
    }
    return m;
}

float peak(const std::vector<float>& v, std::size_t from, std::size_t to)
{
    float m = 0.0f;
    for (std::size_t i = from; i < to && i < v.size(); ++i) {
        m = std::max(m, std::fabs(v[i]));
    }
    return m;
}

ClipNote note(std::uint8_t pitch, pun::engine::ClipTick start, pun::engine::ClipTick length)
{
    ClipNote n;
    n.pitch = pitch;
    n.start = start;
    n.length = length;
    n.velocity = 127;
    return n;
}

} // namespace

TEST_CASE("panic: every voice on every track goes into its release; tails and the transport go on",
          "[panic][engine]")
{
    Engine engine(manual_config());
    engine.set_master_limit_on(false); // exact levels
    // A DELAY in the track's chain (a send into return A until issue #221):
    // a tail that PANIC leaves alone.
    REQUIRE(engine.set_track_fx(0, 0, EffectType::delay));
    REQUIRE(engine.set_track_fx_param(0, 0, DelayEffect::feedback, 0.6f));
    engine.prepare(rate, block);
    for (std::uint8_t t = 0; t < 4; ++t) {
        engine.publish(t, pun::test::sampler_snapshot(pun::test::dc_sample(0.1f, 480000), 60, release_envelope(0.05)));
        REQUIRE(engine.push_command(Command::make_note_on(60, 1.0f, 0, t)));
    }
    REQUIRE(engine.push_command(Command::make_note_on(64, 1.0f, 0, 0))); // two on track 0
    REQUIRE(engine.push_command(Command::make_transport(TransportAction::start)));
    std::vector<float> out;
    render(engine, out, blocks_for(1.0));
    REQUIRE(engine.voices().active_voices() == 5);
    REQUIRE(engine.transport_mode() == Engine::transport_playing);
    const float before = out.back();

    REQUIRE(engine.panic());
    const std::size_t at = out.size();
    render(engine, out, blocks_for(0.05) + 1);
    // A release, not a cut: the level falls smoothly from where it was.
    CHECK(out[at] > 0.9f * before);
    CHECK(max_step(out, at, out.size()) < 0.02f);
    CHECK(engine.voices().active_voices() == 0); // every voice ended within its release
    CHECK(engine.transport_mode() == Engine::transport_playing);
    // The tracks are silent; MAIN still has the DELAY's repeats (no HOLD).
    const std::size_t after = out.size();
    render(engine, out, blocks_for(0.3));
    CHECK(peak(out, after, out.size()) > 0.01f);
    CHECK_FALSE(engine.panic_holding());
}

TEST_CASE("panic: a playing clip plays on; only its sounding note is released", "[panic][engine][clip-play]")
{
    Engine engine(manual_config());
    engine.set_master_limit_on(false);
    engine.prepare(rate, block);
    engine.publish(0, pun::test::sampler_snapshot(pun::test::dc_sample(0.25f, 480000), 60,
                                                  pun::test::instant_envelope()));
    // Two half-bar notes (2 beats each: 48000 frames at 120 BPM).
    ClipContents c;
    c.beats = 4;
    c.notes = {note(60, 0, 1920), note(60, 1920, 1920)};
    const auto id = engine.clip_store().create(c);
    REQUIRE(engine.push_command(Command::make_transport(TransportAction::start)));
    REQUIRE(engine.push_command(Command::make_play_clip(0, id)));
    std::vector<float> out;
    render(engine, out, blocks_for(0.1));
    const auto first = std::find_if(out.begin(), out.end(), [](float v) { return v != 0.0f; });
    REQUIRE(first != out.end());
    const auto f0 = static_cast<std::size_t>(first - out.begin());
    render(engine, out, 20);
    REQUIRE(out.back() == 0.25f);

    REQUIRE(engine.panic());
    const std::size_t at = out.size();
    render(engine, out, blocks_for(1.2));
    CHECK(peak(out, at, f0 + 48000) == 0.0f);            // released at once (release 0) until ...
    CHECK(out[f0 + 48000 + 10] == 0.25f);                  // ... the clip's next note
    CHECK(engine.transport_mode() == Engine::transport_playing);
}

TEST_CASE("panic hold: tails, voices, FX state and gain reductions are cleared, click-free",
          "[panic][engine]")
{
    Engine engine(manual_config());
    // A long release (still sounding at the HOLD), a filter, a DELAY with a
    // lot of feedback and a REVERB in the chain (issue #221: they were the
    // returns), the compressor reducing, LIMIT on (its default).
    REQUIRE(engine.set_track_fx(0, 0, EffectType::filter));
    REQUIRE(engine.set_track_fx(0, 1, EffectType::delay));
    REQUIRE(engine.set_track_fx_param(0, 1, DelayEffect::feedback, 0.8f));
    REQUIRE(engine.set_track_fx_mix(0, 1, 0.5f));
    REQUIRE(engine.set_track_fx(0, 2, EffectType::reverb));
    REQUIRE(engine.set_track_fx_mix(0, 2, 0.5f));
    REQUIRE(engine.set_track_comp_on(0, true));
    REQUIRE(engine.set_track_comp_param(0, CompParam::threshold, -30.0f));
    engine.prepare(rate, block);
    engine.publish(0, pun::test::sampler_snapshot(pun::test::sine_sample(997.0, rate, 10.0, 0.25), 60,
                                                  release_envelope(2.0)));
    REQUIRE(engine.push_command(Command::make_note_on(60, 1.0f, 0, 0)));
    REQUIRE(engine.push_command(Command::make_transport(TransportAction::start)));
    std::vector<float> out;
    render(engine, out, blocks_for(0.5));
    REQUIRE(engine.push_command(Command::make_note_off(60, 0, 0)));
    render(engine, out, blocks_for(0.2)); // releasing, with the tails ringing
    const std::size_t at = out.size();
    const float step_before = max_step(out, at - 9600, at);
    REQUIRE(peak(out, at - 1000, at) > 0.02f);
    REQUIRE(engine.voices().active_voices() == 1);
    REQUIRE(engine.track_compressor(0)->gain_reduction_db() > 1.0f);

    REQUIRE(engine.panic(true));
    render(engine, out, 1);
    CHECK(engine.panic_holding());
    render(engine, out, blocks_for(0.6));
    // Out over 10 ms, then nothing: the voice cut, every DELAY and REVERB
    // tail forgotten, nothing ringing in the filter or the limiter.
    const std::size_t quiet = at + 1500;
    CHECK(max_step(out, at, quiet) <= step_before * 1.2f);
    CHECK(peak(out, quiet, out.size()) == 0.0f);
    CHECK(engine.voices().active_voices() == 0);
    CHECK(engine.track_compressor(0)->gain_reduction_db() == 0.0f);
    CHECK(engine.master_limiter().gain_reduction_db() == 0.0f);
    CHECK_FALSE(engine.panic_holding());
    CHECK(engine.transport_mode() == Engine::transport_playing);

    SECTION("afterwards the track plays as before, with fresh tails")
    {
        REQUIRE(engine.push_command(Command::make_note_on(60, 1.0f, 0, 0)));
        const std::size_t again = out.size();
        render(engine, out, blocks_for(0.5));
        CHECK(peak(out, again, out.size()) > 0.03f); // as before the HOLD (no returns adding to it since issue #221)
    }
}

TEST_CASE("panic hold: the track buses fade over 10 ms and come back for new notes", "[panic][engine]")
{
    // A DC track, no limiter: MAIN is the hush's gain x 0.5.
    Engine engine(manual_config());
    engine.set_master_limit_on(false);
    engine.prepare(rate, block);
    engine.publish(0, pun::test::sampler_snapshot(pun::test::dc_sample(0.5f, 480000), 60, release_envelope(1.0)));
    REQUIRE(engine.push_command(Command::make_note_on(60, 1.0f, 0, 0)));
    std::vector<float> out;
    render(engine, out, 4);
    REQUIRE(out.back() == 0.5f);
    REQUIRE(engine.panic(true));
    const std::size_t at = out.size();
    render(engine, out, 20);
    const auto fade = static_cast<std::size_t>(std::llround(Engine::panic_fade_ms * 0.001 * rate)); // 480
    // The release starts too (0.5 -> a little less over 10 ms) under the fade.
    CHECK(out[at] > 0.49f);
    CHECK(max_step(out, at, at + fade + 1) <= 0.5f / static_cast<float>(fade) * 1.2f);
    CHECK(peak(out, at + fade, out.size()) == 0.0f);
    REQUIRE(engine.push_command(Command::make_note_on(60, 1.0f, 0, 0)));
    render(engine, out, 10);
    CHECK(out.back() == 0.5f);
}

TEST_CASE("panic: the mapping's PANIC and PANIC HOLD actions; Esc Esc", "[panic][input][mapping]")
{
    Mapping m = pun::engine::default_mapping();
    m.bindings.push_back({"midi:ch1:note:20", pun::engine::panic_action(false)});
    m.bindings.push_back({"midi:ch1:cc:21", pun::engine::panic_action(true)});
    InputMapper mapper(m);
    std::vector<Command> out;

    mapper.handle(ControlEvent::press("midi:ch1:note:20", 1.0f, 1.0), out);
    REQUIRE(out.size() == 1);
    CHECK(out[0].type == CommandType::panic);
    CHECK_FALSE(out[0].payload.panic.hold);
    out.clear();
    mapper.handle(ControlEvent::release("midi:ch1:note:20", 1.1), out);
    CHECK(out.empty());
    mapper.handle(ControlEvent::press("midi:ch1:cc:21", 1.0f, 2.0), out);
    REQUIRE(out.size() == 1);
    CHECK(out[0].payload.panic.hold);
    out.clear();

    // Esc Esc: the second press within 0.5 s; a lone Esc does nothing.
    CHECK(mapper.find("key:Escape")->action.type == ActionType::panic);
    mapper.handle(ControlEvent::press("key:Escape", 1.0f, 10.0), out);
    mapper.handle(ControlEvent::release("key:Escape", 10.05), out);
    CHECK(out.empty());
    mapper.handle(ControlEvent::press("key:Escape", 1.0f, 10.3), out);
    REQUIRE(out.size() == 1);
    CHECK(out[0].type == CommandType::panic);
    out.clear();
    mapper.handle(ControlEvent::press("key:Escape", 1.0f, 10.4), out); // a new first press
    CHECK(out.empty());
    mapper.handle(ControlEvent::press("key:Escape", 1.0f, 11.4), out); // too late: first again
    CHECK(out.empty());
    mapper.handle(ControlEvent::press("key:A", 1.0f, 11.5), out); // another control in between
    out.clear();
    mapper.handle(ControlEvent::press("key:Escape", 1.0f, 11.6), out);
    REQUIRE(out.size() == 1);
}

TEST_CASE("panic: PANIC and HOLD over busy tracks don't allocate or lock on the audio thread",
          "[panic][engine][realtime][rt-guard]")
{
    if constexpr (pun::engine::audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        EngineConfig config = manual_config();
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        engine.prepare(rate, block);
        for (std::size_t t = 0; t < engine.track_count(); ++t) {
            engine.publish(t, pun::test::sampler_snapshot(pun::test::sine_sample(200.0 + 50.0 * static_cast<double>(t),
                                                                                 rate, 2.0, 0.05),
                                                          60, release_envelope(0.3)));
            REQUIRE(engine.set_track_fx(t, 0, t % 2 == 0 ? EffectType::filter : EffectType::tremolo));
            // A DELAY and a REVERB on half the tracks (the sends until issue #221).
            if (t % 2 == 0) {
                REQUIRE(engine.set_track_fx(t, 1, EffectType::delay));
                REQUIRE(engine.set_track_fx(t, 2, EffectType::reverb));
            }
            REQUIRE(engine.set_track_comp_on(t, t % 3 == 0));
        }
        REQUIRE(engine.push_command(Command::make_transport(TransportAction::start)));
        std::vector<float> out;
        for (int round = 0; round < 40; ++round) {
            for (std::size_t t = 0; t < engine.track_count(); ++t) {
                REQUIRE(engine.push_command(
                    Command::make_note_on(static_cast<std::uint8_t>(60 + round % 5), 1.0f, 0, static_cast<std::uint8_t>(t))));
            }
            render(engine, out, 3);
            REQUIRE(engine.panic(round % 3 == 0));
            render(engine, out, round % 2 == 0 ? 2 : 6);
        }
        for (const float v : out) {
            REQUIRE(std::isfinite(v));
        }
        CHECK(log.total() == 0);
    } else {
        SUCCEED("guard compiled out in release builds");
    }
}

// Issue #74: PANIC caps every release at 50 ms.

TEST_CASE("panic: a long release is capped at 50 ms, held or already releasing, without a click",
          "[panic][engine]")
{
    Engine engine(manual_config());
    engine.set_master_limit_on(false);
    engine.prepare(rate, block);
    // Track 0 held, track 1 already in its 30 s release at the PANIC.
    for (std::uint8_t t = 0; t < 2; ++t) {
        engine.publish(t, pun::test::sampler_snapshot(pun::test::dc_sample(0.4f, 96000), 60, release_envelope(30.0)));
        REQUIRE(engine.push_command(Command::make_note_on(60, 1.0f, 0, t)));
    }
    std::vector<float> out;
    render(engine, out, blocks_for(0.2));
    REQUIRE(engine.push_command(Command::make_note_off(60, 0, 1)));
    render(engine, out, blocks_for(0.5));
    REQUIRE(engine.voices().active_voices() == 2);
    const float before = out.back();
    REQUIRE(before > 0.7f);

    REQUIRE(engine.panic());
    const std::size_t at = out.size();
    render(engine, out, blocks_for(0.2));
    const auto within = static_cast<std::size_t>(0.06 * rate);
    const float floor = std::pow(10.0f, -90.0f / 20.0f);
    CHECK(out[at] > 0.95f * before);                 // from where it was, ...
    CHECK(max_step(out, at - 1, out.size()) < 0.003f); // ... an exponential over 2400 frames, no step
    CHECK(peak(out, at + within, out.size()) < floor);
    CHECK(engine.voices().active_voices() == 0);

    SECTION("the R moved during the capped release doesn't stretch it")
    {
        AmpEnvelope env;
        AmpEnvelopeSettings s = release_envelope(30.0);
        env.start(s, rate);
        for (int i = 0; i < 1000; ++i) {
            (void)env.next();
        }
        env.release_within(2400);
        s.release_seconds = 20.0;
        env.retime(AmpEnvelope::times(s, rate));
        std::uint32_t frames = 0;
        while (!env.idle() && frames < 10000) {
            (void)env.next();
            ++frames;
        }
        CHECK(frames <= 2400);
    }
}

TEST_CASE("panic: a release shorter than 50 ms runs as a note off would", "[panic][engine]")
{
    std::vector<float> outs[2];
    for (int k = 0; k < 2; ++k) {
        Engine engine(manual_config());
        engine.set_master_limit_on(false);
        engine.prepare(rate, block);
        engine.publish(0, pun::test::sampler_snapshot(pun::test::dc_sample(0.4f, 480000), 60, release_envelope(0.01)));
        REQUIRE(engine.push_command(Command::make_note_on(60, 1.0f, 0, 0)));
        render(engine, outs[k], 10);
        if (k == 0) {
            REQUIRE(engine.push_command(Command::make_note_off(60, 0, 0)));
        } else {
            REQUIRE(engine.panic());
        }
        render(engine, outs[k], 10);
    }
    REQUIRE(outs[0].size() == outs[1].size());
    CHECK(outs[0] == outs[1]);
    CHECK(outs[1][10 * block + 200] > 0.0f); // still releasing 200 frames in
    CHECK(outs[1].back() == 0.0f);
}

TEST_CASE("panic: a clip's next note sounds with its own long release", "[panic][engine][clip-play]")
{
    Engine engine(manual_config());
    engine.set_master_limit_on(false);
    engine.prepare(rate, block);
    engine.publish(0, pun::test::sampler_snapshot(pun::test::dc_sample(0.25f, 144000), 60, release_envelope(1.0)));
    // Two one-beat notes, a half bar apart (24000 frames a beat at 120 BPM).
    ClipContents c;
    c.beats = 4;
    c.notes = {note(60, 0, 960), note(60, 1920, 960)};
    const auto id = engine.clip_store().create(c);
    REQUIRE(engine.push_command(Command::make_transport(TransportAction::start)));
    REQUIRE(engine.push_command(Command::make_play_clip(0, id)));
    std::vector<float> out;
    render(engine, out, blocks_for(0.1));
    const auto first = std::find_if(out.begin(), out.end(), [](float v) { return v != 0.0f; });
    REQUIRE(first != out.end());
    const auto f0 = static_cast<std::size_t>(first - out.begin());
    render(engine, out, 20);

    REQUIRE(engine.panic());
    const std::size_t at = out.size();
    render(engine, out, blocks_for(1.8));
    CHECK(peak(out, at + static_cast<std::size_t>(0.06 * rate), f0 + 48000) == 0.0f);
    CHECK(out[f0 + 48000 + 10] > 0.0f);                  // the next note sounds ...
    CHECK(out[f0 + 72000 + 4800] > 0.1f);                // ... and 0.1 s after its end still rings (R 1 s)
}
