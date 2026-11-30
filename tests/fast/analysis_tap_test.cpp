// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// SPECTRUM analysis taps (issue #223, ADR 0249, 0261): MAIN after the
// limiter and before the master fader, a track's PRE (its bus before TRACK
// FX) and POST (after its chain, compressor and channel), as mono
// (L + R) / 2 into rings the control thread reads. The ring on its own
// (latest frames, overrun, the counter, ids), each point's samples, MUTE /
// SOLO / CUE, no tap = the same output and no work, add / drop while
// playing, set changes and prepare(), and the audio-thread guard.

#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/analysis_tap.hpp>
#include <pun/engine/effect.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/set_state.hpp>
#include <pun/engine/track_channel.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

using pun::engine::AnalysisPoint;
using pun::engine::AnalysisRead;
using pun::engine::AnalysisRing;
using pun::engine::AnalysisTapId;
using pun::engine::Command;
using pun::engine::Engine;
using pun::engine::EngineConfig;

namespace {

constexpr double rate = 48000.0;
constexpr std::uint32_t block = 128;

EngineConfig config()
{
    EngineConfig c = pun::test::manual_pitch_cache({}, 0);
    c.sound_shaper.background = false;
    c.key_analyzer.background = false;
    c.take_copier_background = false;
    return c;
}

// MAIN's output, `channels` wide (2, or 4 with CUE on 3 / 4).
struct Out {
    std::vector<float> l, r, cue_l, cue_r;
};

void render(Engine& engine, std::size_t blocks, Out* out = nullptr, std::uint32_t channels = 2)
{
    std::vector<float> buf(4 * static_cast<std::size_t>(block));
    for (std::size_t b = 0; b < blocks; ++b) {
        float* outputs[4] = {buf.data(), buf.data() + block, buf.data() + 2 * block, buf.data() + 3 * block};
        engine.render(nullptr, 0, outputs, channels, block);
        pun::engine::Event e{};
        while (engine.pop_event(e)) {
        }
        if (out != nullptr) {
            out->l.insert(out->l.end(), outputs[0], outputs[0] + block);
            out->r.insert(out->r.end(), outputs[1], outputs[1] + block);
            if (channels == 4) {
                out->cue_l.insert(out->cue_l.end(), outputs[2], outputs[2] + block);
                out->cue_r.insert(out->cue_r.end(), outputs[3], outputs[3] + block);
            }
        }
    }
}

// A DC of `value` on `track`, held (instant envelope: flat from the first frame).
void hold_dc(Engine& engine, std::size_t track, float value)
{
    engine.publish(track, pun::test::sampler_snapshot(pun::test::dc_sample(value, 96000), 60,
                                                      pun::test::instant_envelope()));
    REQUIRE(engine.push_command(Command::make_note_on(60, 1.0f, 0, static_cast<std::uint8_t>(track))));
}

std::vector<float> latest(const Engine& engine, AnalysisTapId id, std::size_t n, AnalysisRead* info = nullptr)
{
    std::vector<float> v(n, -99.0f);
    const AnalysisRead r = engine.read_analysis_tap(id, v);
    v.resize(r.frames);
    if (info != nullptr) {
        *info = r;
    }
    return v;
}

float max_abs(const std::vector<float>& v)
{
    float m = 0.0f;
    for (const float x : v) {
        m = std::max(m, std::fabs(x));
    }
    return m;
}

} // namespace

TEST_CASE("analysis ring: the latest frames, oldest first, as mono", "[analysis][spectrum]")
{
    AnalysisRing ring(16);
    CHECK(ring.capacity() == 16);
    std::vector<float> out(32, -1.0f);
    CHECK(ring.read_latest(5, out).frames == 0); // no tap yet
    ring.start(5, rate);
    AnalysisRead r = ring.read_latest(5, out);
    CHECK(r.frames == 0);
    CHECK(r.end == 0);
    CHECK(r.sample_rate == rate);

    // (L + R) / 2: left i, right 3i -> 2i.
    std::vector<float> l(10), rr(10);
    for (int i = 0; i < 10; ++i) {
        l[i] = static_cast<float>(i);
        rr[i] = static_cast<float>(3 * i);
    }
    ring.write(l.data(), rr.data(), 10);
    r = ring.read_latest(5, std::span<float>(out.data(), 8));
    REQUIRE(r.frames == 8);
    CHECK(r.end == 10);
    for (int i = 0; i < 8; ++i) {
        CHECK(out[i] == static_cast<float>(2 * (i + 2)));
    }
    // right nullptr: left alone.
    const float one[1] = {7.0f};
    ring.write(one, nullptr, 1);
    r = ring.read_latest(5, std::span<float>(out.data(), 1));
    CHECK(r.frames == 1);
    CHECK(out[0] == 7.0f);
    CHECK(r.end == 11);
    // Another id reads nothing.
    CHECK(ring.read_latest(6, out).frames == 0);
    CHECK(ring.read_latest(0, out).frames == 0);
}

TEST_CASE("analysis ring: an overrun drops the oldest; the counter tells the reader what it missed",
          "[analysis][spectrum]")
{
    AnalysisRing ring(16);
    ring.start(1, rate);
    std::vector<float> v(100);
    for (int i = 0; i < 100; ++i) {
        v[i] = static_cast<float>(i);
    }
    ring.write(v.data(), v.data(), 10); // frames 0..9
    std::vector<float> out(64);
    AnalysisRead r = ring.read_latest(1, out);
    REQUIRE(r.frames == 10);
    CHECK(r.end == 10);
    const std::uint64_t last_end = r.end;
    // 30 more (10..39): the ring holds 16; the oldest went.
    ring.write(v.data() + 10, v.data() + 10, 30);
    r = ring.read_latest(1, out);
    REQUIRE(r.frames == 16);
    CHECK(r.end == 40);
    for (int i = 0; i < 16; ++i) {
        CHECK(out[i] == static_cast<float>(24 + i));
    }
    CHECK(r.end - r.frames - last_end == 14); // frames 10..23 missed
    // A write longer than the ring keeps its newest.
    ring.write(v.data() + 40, v.data() + 40, 60); // 40..99
    r = ring.read_latest(1, out);
    REQUIRE(r.frames == 16);
    CHECK(r.end == 100);
    CHECK(out[0] == 84.0f);
    CHECK(out[15] == 99.0f);

    // A new tap on the ring: its count starts at 0, the old frames are not its.
    ring.stop();
    CHECK(ring.read_latest(1, out).frames == 0);
    ring.start(2, rate);
    r = ring.read_latest(2, out);
    CHECK(r.frames == 0);
    CHECK(r.end == 0);
    ring.write(v.data(), v.data(), 3);
    r = ring.read_latest(2, out);
    CHECK(r.frames == 3);
    CHECK(r.end == 3);
    CHECK(out[2] == 2.0f);
    // restart (a new rate): the count runs on, only the frames after it read.
    ring.restart(96000.0);
    r = ring.read_latest(2, out);
    CHECK(r.frames == 0);
    CHECK(r.end == 3);
    CHECK(r.sample_rate == 96000.0);
    ring.write(v.data() + 50, v.data() + 50, 2);
    r = ring.read_latest(2, out);
    CHECK(r.frames == 2);
    CHECK(r.end == 5);
    CHECK(out[0] == 50.0f);
}

TEST_CASE("analysis taps: PRE before the chain, POST after chain and channel, MAIN before the master fader",
          "[analysis][spectrum][engine]")
{
    Engine engine(config());
    engine.set_master_limit_on(false); // MAIN = the one track's POST, exactly
    REQUIRE(engine.set_track_fx(0, 0, pun::engine::EffectType::pass_through));
    REQUIRE(engine.set_track_fx_param(0, 0, pun::engine::PassThroughEffect::gain, 0.5f));
    REQUIRE(engine.set_track_level(0, -6.0f));
    REQUIRE(engine.set_track_pan(0, 0.5f));
    REQUIRE(engine.set_master_level_db(-12.0f));
    engine.prepare(rate, block);
    const AnalysisTapId pre = engine.add_analysis_tap(AnalysisPoint::track_pre, 0);
    const AnalysisTapId post = engine.add_analysis_tap(AnalysisPoint::track_post, 0);
    const AnalysisTapId main = engine.add_analysis_tap(AnalysisPoint::main);
    REQUIRE(pre.valid());
    REQUIRE(post.valid());
    REQUIRE(main.valid());
    CHECK(engine.analysis_taps_active() == 3);
    hold_dc(engine, 0, 0.4f);
    Out out;
    render(engine, 40, &out); // the channel's and the fader's ramps settled

    AnalysisRead info{};
    const std::vector<float> p = latest(engine, pre, 1024, &info);
    REQUIRE(p.size() == 1024);
    CHECK(info.end == 40 * block);
    CHECK(info.sample_rate == rate);
    const std::vector<float> q = latest(engine, post, 1024);
    const std::vector<float> m = latest(engine, main, 1024);
    REQUIRE(q.size() == 1024);
    REQUIRE(m.size() == 1024);
    const pun::engine::PanGains pan = pun::engine::pan_gains(0.5f);
    const double level = std::pow(10.0, -6.0 / 20.0);
    const double post_want = 0.4 * 0.5 * level * (pan.left + pan.right) / 2.0;
    const double fader = std::pow(10.0, -12.0 / 20.0);
    const std::size_t n = out.l.size();
    for (std::size_t i = 0; i < 1024; ++i) {
        CHECK(p[i] == Catch::Approx(0.4).margin(1e-6));
        CHECK(q[i] == Catch::Approx(post_want).margin(1e-6));
        CHECK(m[i] == q[i]); // one track into MAIN, the limiter OFF: the same samples
        // The output is MAIN through the fader; frame for frame with the tap.
        const std::size_t at = n - 1024 + i;
        CHECK((out.l[at] + out.r[at]) * 0.5f == Catch::Approx(m[i] * fader).margin(1e-6));
    }
}

TEST_CASE("analysis taps: MAIN is after the limiter", "[analysis][spectrum][engine]")
{
    Engine engine(config());
    engine.set_master_limit_on(true);
    REQUIRE(engine.set_master_limit_param(pun::engine::LimitParam::ceiling, -12.0f));
    engine.prepare(rate, block);
    const AnalysisTapId main = engine.add_analysis_tap(AnalysisPoint::main);
    const AnalysisTapId post = engine.add_analysis_tap(AnalysisPoint::track_post, 0);
    hold_dc(engine, 0, 0.8f);
    Out out;
    render(engine, 100, &out);
    const std::vector<float> m = latest(engine, main, 512);
    const std::vector<float> q = latest(engine, post, 512);
    REQUIRE(m.size() == 512);
    CHECK(max_abs(q) == Catch::Approx(0.8).margin(1e-6));     // before: the full DC
    CHECK(max_abs(m) <= std::pow(10.0, -12.0 / 20.0) + 1e-4); // after: held to the ceiling
    CHECK(m.back() == Catch::Approx((out.l.back() + out.r.back()) * 0.5f).margin(1e-7)); // the fader at 0 dB
}

TEST_CASE("analysis taps: a muted or solo-cut track's POST is silent, its PRE is not; a cued track's POST is "
          "what it sends to CUE",
          "[analysis][spectrum][engine][cue]")
{
    Engine engine(config());
    engine.set_master_limit_on(false);
    engine.prepare(rate, block);
    engine.set_cue_output(2);
    const AnalysisTapId pre0 = engine.add_analysis_tap(AnalysisPoint::track_pre, 0);
    const AnalysisTapId post0 = engine.add_analysis_tap(AnalysisPoint::track_post, 0);
    const AnalysisTapId post1 = engine.add_analysis_tap(AnalysisPoint::track_post, 1);
    const AnalysisTapId main = engine.add_analysis_tap(AnalysisPoint::main);
    hold_dc(engine, 0, 0.25f);
    hold_dc(engine, 1, 0.5f);
    render(engine, 20, nullptr, 4);
    CHECK(latest(engine, post0, 256).back() == Catch::Approx(0.25).margin(1e-6));
    CHECK(latest(engine, main, 256).back() == Catch::Approx(0.75).margin(1e-6));

    SECTION("MUTE")
    {
        REQUIRE(engine.set_track_mute(0, true));
        render(engine, 20, nullptr, 4);
        CHECK(max_abs(latest(engine, post0, 512)) == 0.0f);
        CHECK(latest(engine, pre0, 512).back() == Catch::Approx(0.25).margin(1e-6));
        CHECK(latest(engine, main, 512).back() == Catch::Approx(0.5).margin(1e-6));
    }
    SECTION("SOLO on the other track")
    {
        REQUIRE(engine.set_track_solo(1, true));
        render(engine, 20, nullptr, 4);
        CHECK(max_abs(latest(engine, post0, 512)) == 0.0f);
        CHECK(latest(engine, post1, 512).back() == Catch::Approx(0.5).margin(1e-6));
        CHECK(latest(engine, pre0, 512).back() == Catch::Approx(0.25).margin(1e-6));
    }
    SECTION("CUE")
    {
        REQUIRE(engine.set_cue_mix(0.0f)); // CUE alone
        REQUIRE(engine.set_track_cue(0, true));
        Out out;
        render(engine, 20, &out, 4);
        // Its POST is its channel's output, now on CUE; MAIN goes without it.
        const std::vector<float> q = latest(engine, post0, 512);
        CHECK(q.back() == Catch::Approx(0.25).margin(1e-6));
        CHECK(latest(engine, main, 512).back() == Catch::Approx(0.5).margin(1e-6));
        CHECK(out.cue_l.back() == Catch::Approx(0.25).margin(1e-6));
    }
}

TEST_CASE("analysis taps: no tap, the same output and no work; taps on, the same output", "[analysis][spectrum][engine]")
{
    // Three tracks, a chain, Level, Pan, a compressor, the limiter ON:
    // the plain engine, one with every kind of tap on, one whose taps
    // came and went. MAIN is the same bit for bit in all three.
    const auto setup = [](Engine& e) {
        e.prepare(rate, block);
        REQUIRE(e.set_track_fx(0, 0, pun::engine::EffectType::distortion));
        REQUIRE(e.set_track_level(1, -3.5f));
        REQUIRE(e.set_track_pan(1, -0.7f));
        REQUIRE(e.set_track_pan(2, 0.3f));
        REQUIRE(e.set_track_comp_on(2, true));
        REQUIRE(e.set_track_comp_param(2, pun::engine::CompParam::threshold, -30.0f));
        for (std::size_t t = 0; t < 3; ++t) {
            e.publish(t, pun::test::sampler_snapshot(pun::test::sine_sample(220.0 * static_cast<double>(t + 1), rate, 2.0, 0.6),
                                                     60, pun::test::instant_envelope()));
            REQUIRE(e.push_command(Command::make_note_on(60, 0.9f, 0, static_cast<std::uint8_t>(t))));
        }
    };
    Engine plain(config());
    Engine tapped(config());
    Engine dropped(config());
    setup(plain);
    setup(tapped);
    setup(dropped);
    REQUIRE(tapped.add_analysis_tap(AnalysisPoint::main).valid());
    for (std::size_t t = 0; t < 3; ++t) {
        REQUIRE(tapped.add_analysis_tap(AnalysisPoint::track_pre, t).valid());
        REQUIRE(tapped.add_analysis_tap(AnalysisPoint::track_post, t).valid());
    }
    REQUIRE(tapped.add_analysis_tap(AnalysisPoint::track_post, 7).valid()); // a silent track
    CHECK(tapped.analysis_taps_active() == 8);
    std::vector<AnalysisTapId> ids;
    ids.push_back(dropped.add_analysis_tap(AnalysisPoint::main));
    ids.push_back(dropped.add_analysis_tap(AnalysisPoint::track_post, 1));
    ids.push_back(dropped.add_analysis_tap(AnalysisPoint::track_pre, 2));

    Out a, b, c;
    render(plain, 30, &a);
    render(tapped, 30, &b);
    render(dropped, 10, &c);
    for (const AnalysisTapId id : ids) {
        REQUIRE(dropped.drop_analysis_tap(id));
    }
    CHECK(dropped.analysis_taps_active() == 0);
    render(dropped, 1, &c); // the drops taken
    const std::uint64_t after_drop = dropped.analysis_frames_written();
    CHECK(after_drop == 10 * 3 * block);
    render(dropped, 19, &c);
    CHECK(dropped.analysis_frames_written() == after_drop); // no work once dropped

    CHECK(plain.analysis_frames_written() == 0); // never a tap: none of their work ran
    CHECK(tapped.analysis_frames_written() == 30 * 8 * block);
    REQUIRE(a.l.size() == b.l.size());
    REQUIRE(a.l.size() == c.l.size());
    CHECK(max_abs(a.l) > 0.1f);
    CHECK(a.l == b.l);
    CHECK(a.r == b.r);
    CHECK(a.l == c.l);
    CHECK(a.r == c.r);
}

TEST_CASE("analysis taps: the frame counter, add and drop while playing, 8 at most, ids never reused",
          "[analysis][spectrum][engine]")
{
    Engine engine(config());
    engine.prepare(rate, block);
    hold_dc(engine, 0, 0.3f);
    render(engine, 10);

    // Bad requests.
    CHECK(!engine.add_analysis_tap(AnalysisPoint::track_pre, engine.track_count()).valid());
    CHECK(!engine.add_analysis_tap(static_cast<AnalysisPoint>(9), 0).valid());
    CHECK(!engine.drop_analysis_tap(AnalysisTapId{}));
    CHECK(!engine.drop_analysis_tap(AnalysisTapId{12345}));

    const AnalysisTapId first = engine.add_analysis_tap(AnalysisPoint::track_post, 0);
    REQUIRE(first.valid());
    // Not taken by the audio thread yet: nothing to read.
    AnalysisRead info{};
    CHECK(latest(engine, first, 4096, &info).empty());
    CHECK(info.sample_rate == 0.0);
    render(engine, 5);
    std::vector<float> v = latest(engine, first, 4096, &info);
    CHECK(v.size() == 5 * block); // from the block it started in
    CHECK(info.end == 5 * block);
    CHECK(v.back() == Catch::Approx(0.3).margin(1e-6));
    // A reader 4096 + a hop wide over a longer stretch: the latest frames.
    render(engine, 60);
    v = latest(engine, first, 4096 + 2048, &info);
    CHECK(v.size() == 4096 + 2048);
    CHECK(info.end == 65 * block);
    // Past the ring: an overrun keeps the newest, the counter shows the gap.
    const std::uint64_t last = info.end;
    render(engine, 200); // 25600 frames, more than the ring holds
    v = latest(engine, first, pun::engine::analysis_ring_frames + 500, &info);
    CHECK(v.size() == pun::engine::analysis_ring_frames);
    CHECK(info.end == 265 * block);
    CHECK(info.end - info.frames > last); // frames were missed

    // Up to 8: the 9th is refused.
    std::vector<AnalysisTapId> ids{first};
    for (int i = 0; i < 7; ++i) {
        ids.push_back(engine.add_analysis_tap(i % 2 == 0 ? AnalysisPoint::main : AnalysisPoint::track_pre, 0));
        REQUIRE(ids.back().valid());
    }
    CHECK(engine.analysis_taps_active() == 8);
    CHECK(!engine.add_analysis_tap(AnalysisPoint::main).valid());
    render(engine, 2);
    for (const AnalysisTapId id : ids) {
        CHECK(latest(engine, id, 64).size() == 64);
    }

    // Drop one while playing: its id reads nothing at once; a new tap takes
    // the slot with a new id, its count from 0; the old id stays dead.
    REQUIRE(engine.drop_analysis_tap(first));
    CHECK(!engine.drop_analysis_tap(first));
    CHECK(latest(engine, first, 64).empty());
    const AnalysisTapId again = engine.add_analysis_tap(AnalysisPoint::track_pre, 0);
    REQUIRE(again.valid());
    CHECK(again != first);
    render(engine, 3);
    v = latest(engine, again, 4096, &info);
    CHECK(v.size() == 3 * block);
    CHECK(info.end == 3 * block);
    CHECK(latest(engine, first, 64).empty());
    // Every other tap ran on.
    for (std::size_t i = 1; i < ids.size(); ++i) {
        CHECK(latest(engine, ids[i], 4096).size() == 5 * block);
    }
}

TEST_CASE("analysis taps: a set change leaves a tap on its track; prepare restarts it at the new rate",
          "[analysis][spectrum][engine]")
{
    Engine engine(config());
    engine.prepare(rate, block);
    const AnalysisTapId post = engine.add_analysis_tap(AnalysisPoint::track_post, 0);
    hold_dc(engine, 0, 0.3f);
    render(engine, 10);
    CHECK(latest(engine, post, 256).back() == Catch::Approx(0.3).margin(1e-6));

    // A set loaded (its mixer settings: the limiter OFF, track 1 at -6 dB):
    // the same tap, its count running on, reading what the track now puts
    // out (with one track sounding, MAIN's output).
    pun::engine::SetState set = engine.capture_set();
    set.master.limit_on = false;
    if (set.channels.empty()) {
        set.channels.resize(1);
    }
    set.channels[0].level_db = -6.0f;
    REQUIRE(engine.restore_set(set));
    Out out;
    render(engine, 40, &out);
    AnalysisRead info{};
    std::vector<float> v = latest(engine, post, 256, &info);
    REQUIRE(v.size() == 256);
    CHECK(info.end == 50 * block);
    CHECK(v.back() == Catch::Approx(0.3 * std::pow(10.0, -6.0 / 20.0)).margin(1e-6));
    CHECK(v.back() == (out.l.back() + out.r.back()) * 0.5f);

    // prepare() at 96 kHz: the same id, only frames at the new rate.
    engine.prepare(96000.0, 256);
    v = latest(engine, post, 4096, &info);
    CHECK(v.empty());
    CHECK(info.sample_rate == 96000.0);
    CHECK(info.end == 50 * block);
    std::vector<float> buf(2 * 256);
    float* outputs[2] = {buf.data(), buf.data() + 256};
    engine.render(nullptr, 0, outputs, 2, 256);
    v = latest(engine, post, 4096, &info);
    CHECK(v.size() == 256);
    CHECK(info.end == 50 * block + 256);
}

TEST_CASE("analysis taps: no allocation or lock on the audio thread, taps coming and going",
          "[analysis][spectrum][engine][realtime][rt-guard]")
{
    if constexpr (pun::engine::audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        EngineConfig c = config();
        c.violation_handler = &pun::test::ViolationLog::record;
        c.violation_context = &log;
        Engine engine(c);
        engine.prepare(rate, block);
        engine.set_cue_output(2);
        for (std::size_t t = 0; t < 4; ++t) {
            hold_dc(engine, t, 0.1f * static_cast<float>(t + 1));
        }
        REQUIRE(engine.set_track_fx(1, 0, pun::engine::EffectType::pass_through));
        REQUIRE(engine.set_track_cue(3, true));
        std::vector<AnalysisTapId> ids;
        std::vector<float> read(8192);
        for (int round = 0; round < 120; ++round) {
            if (ids.size() < 8 && round % 3 != 2) {
                const auto point = static_cast<AnalysisPoint>(round % 3);
                const AnalysisTapId id = engine.add_analysis_tap(point, static_cast<std::size_t>(round % 5));
                if (id.valid()) {
                    ids.push_back(id);
                }
            } else if (!ids.empty()) {
                REQUIRE(engine.drop_analysis_tap(ids.front()));
                ids.erase(ids.begin());
            }
            if (round % 17 == 0) {
                (void)engine.set_track_mute(0, round % 34 == 0);
            }
            render(engine, 3, nullptr, 4);
            for (const AnalysisTapId id : ids) {
                (void)engine.read_analysis_tap(id, read);
            }
        }
        CHECK(engine.analysis_frames_written() > 0);
        CHECK(log.total() == 0);
    }
}
