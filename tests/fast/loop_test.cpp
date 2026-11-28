// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The loop (issue #22, ADR 0010, 0025, 0046): on / off per zone, with its
// start and end in source frames inside S..E and an X-Fade; FWD and REV
// loops wrap with a seam crossfade, P-P turns at the loop's points with
// the turnaround of ADR 0042 and is refused without a loop. Moving the
// points while notes sound doesn't glitch.

#include "support/offline_render.hpp"
#include "support/realtime_stress.hpp"
#include "support/signal_analysis.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/amp_envelope.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/loop.hpp>
#include <pun/engine/project_snapshot.hpp>
#include <pun/engine/resampler.hpp>
#include <pun/engine/sample.hpp>
#include <pun/engine/sound_shape.hpp>
#include <pun/engine/trim_snap.hpp>
#include <pun/engine/voice_pool.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <random>
#include <span>
#include <thread>
#include <utility>
#include <vector>

using Catch::Approx;
using pun::engine::AmpEnvelopeSettings;
using pun::engine::Command;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::Event;
using pun::engine::EventType;
using pun::engine::KeySource;
using pun::engine::LoopPoints;
using pun::engine::PlayDirection;
using pun::engine::ResamplerKind;
using pun::engine::Sample;
using pun::engine::ShapeReadout;
using pun::engine::SoundShape;
using pun::engine::TrimSnap;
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

void append(AudioBuffer& to, const AudioBuffer& more)
{
    for (std::size_t c = 0; c < to.channels.size(); ++c) {
        to.channels[c].insert(to.channels[c].end(), more.channels[c].begin(), more.channels[c].end());
    }
}

struct Zone {
    std::shared_ptr<const Sample> sample;
    ZoneLoop loop;
    PlayDirection direction = PlayDirection::forward;
    std::uint8_t root = 60;
    AmpEnvelopeSettings amp = pun::test::instant_envelope();
    ResamplerKind resampler = ResamplerKind::sinc;
};

void publish(Engine& engine, const Zone& z)
{
    auto s = pun::test::sampler_snapshot(z.sample, z.root, z.amp);
    s->zone.resampler = z.resampler;
    s->zone.direction = z.direction;
    s->zone.loop = z.loop;
    engine.publish(std::move(s));
}

ZoneLoop loop_of(std::int64_t start, std::int64_t end, double crossfade_ms = 0.0)
{
    ZoneLoop l;
    l.on = true;
    l.start = start;
    l.end = end;
    l.crossfade_ms = crossfade_ms;
    return l;
}

double max_step(std::span<const float> s, std::size_t from, std::size_t to)
{
    double m = 0.0;
    for (std::size_t i = std::max<std::size_t>(from, 1); i < to && i < s.size(); ++i) {
        m = std::max(m, std::fabs(static_cast<double>(s[i]) - static_cast<double>(s[i - 1])));
    }
    return m;
}

double max_second_difference(std::span<const float> s, std::size_t from, std::size_t to)
{
    double m = 0.0;
    for (std::size_t i = std::max<std::size_t>(from, 1); i + 1 < std::min(to, s.size()); ++i) {
        const double d = static_cast<double>(s[i + 1]) - 2.0 * s[i] + s[i - 1];
        m = std::max(m, std::fabs(d));
    }
    return m;
}

std::shared_ptr<const Sample> noise_sample(std::size_t frames, unsigned seed)
{
    std::mt19937 rng(seed);
    std::uniform_real_distribution<float> d(-0.5f, 0.5f);
    std::vector<float> v(frames);
    for (float& x : v) {
        x = d(rng);
    }
    return Sample::make_mono(rate48, v);
}

// Publishes and renders `frames`; then, if the engine has not taken the
// snapshot yet (a fast offline render outruns housekeeping, which frees
// replaced snapshots every 5 ms), renders frame by frame until it has.
AudioBuffer publish_and_play(Engine& engine, const Zone& z, std::int64_t frames)
{
    publish(engine, z);
    AudioBuffer out = play(engine, frames);
    const LoopPoints want = pun::engine::resolve_loop(z.loop, *z.sample, ShapeReadout{}, false);
    for (int i = 0; i < 2000 && !(engine.voices().loop() == want); ++i) {
        std::this_thread::sleep_for(std::chrono::microseconds(500));
        append(out, play(engine, 1));
    }
    CHECK(engine.voices().loop() == want);
    return out;
}

const char* source_name(KeySource s)
{
    return s == KeySource::root ? "root" : s == KeySource::cached ? "cached" : s == KeySource::live ? "live" : "?";
}

} // namespace

// Points ---------------------------------------------------------------------

TEST_CASE("loop points are source frames, mapped onto the shaped sound and clamped to S..E", "[loop][points]")
{
    const auto source = pun::test::sine_sample(220.0, rate48, 1.0, 0.5); // 48000 frames
    SoundShape shape;
    shape.start = 12000;
    shape.end = 36000;
    shape.speed = 2.0;
    const ShapeReadout r = pun::engine::read_shape(*source, shape);
    REQUIRE(r.frames == Approx(12000).margin(2));
    const auto shaped = Sample::make_mono(rate48, std::vector<float>(static_cast<std::size_t>(r.frames), 0.0f));
    const double scale = static_cast<double>(r.frames) / 24000.0;

    SECTION("mapped at the speed")
    {
        const LoopPoints p = pun::engine::resolve_loop(loop_of(18000, 30000, 10.0), *shaped, r, true);
        CHECK(p.on);
        CHECK(p.start == Approx(6000 * scale));
        CHECK(p.end == Approx(18000 * scale));
        CHECK(p.crossfade == Approx(480.0)); // 10 ms at the sound's rate
    }
    SECTION("clamped to S..E; E by default; the X-Fade to the frames before the start")
    {
        const LoopPoints p = pun::engine::resolve_loop(loop_of(0, -1, 10.0), *shaped, r, true);
        CHECK(p.start == 0.0);
        CHECK(p.end == Approx(static_cast<double>(r.frames)));
        CHECK(p.crossfade == 0.0); // nothing before the start: a hard seam
        const LoopPoints q = pun::engine::resolve_loop(loop_of(12100, 40000, 10.0), *shaped, r, true);
        CHECK(q.crossfade == Approx(100 * scale));
    }
    SECTION("the X-Fade is at most half the loop; a loop is at least 64 frames")
    {
        const LoopPoints p = pun::engine::resolve_loop(loop_of(20000, 20400, 100.0), *shaped, r, true);
        CHECK(p.crossfade == Approx(0.5 * p.length()));
        const LoopPoints q = pun::engine::resolve_loop(loop_of(20000, 20000), *shaped, r, true);
        CHECK(q.on);
        CHECK(q.length() == LoopPoints::min_frames);
    }
    SECTION("off, and a zone without a source (the sample's own frames)")
    {
        ZoneLoop off = loop_of(18000, 30000);
        off.on = false;
        CHECK_FALSE(pun::engine::resolve_loop(off, *shaped, r, true).on);
        const LoopPoints p = pun::engine::resolve_loop(loop_of(1000, 5000, 1.0), *source, ShapeReadout{}, false);
        CHECK(p.start == 1000.0);
        CHECK(p.end == 5000.0);
        CHECK(p.crossfade == Approx(48.0));
        const LoopPoints c = pun::engine::clamp_loop(pun::engine::resolve_loop(loop_of(1000, -1), *source, {}, false), 30000);
        CHECK(c.end == 30000.0);
    }
}

TEST_CASE("turning the loop on places it on the last bar of S..E, snapped", "[loop][points]")
{
    // 4 bars at 120 BPM, 4/4: 96000 frames a bar.
    const auto take = pun::test::sine_sample(110.0, rate48, 8.0, 0.5);
    SoundShape shape;
    shape.tempo_bpm = 120.0;
    SECTION("1/16, as is")
    {
        const ShapeReadout r = pun::engine::read_shape(*take, shape);
        const ZoneLoop l = pun::engine::default_loop(*take, r, TrimSnap::sixteenth, 120.0, 4);
        CHECK(l.on);
        CHECK(l.start == 288000);
        CHECK(l.end == 384000);
        CHECK(l.crossfade_ms == ZoneLoop::default_crossfade_ms);
    }
    SECTION("1/16, E off the grid: the start lands on the nearest 1/16 (ADR 0126)")
    {
        // A bar before E is 284000; the 1/16s (6000 frames) round it to 282000.
        shape.end = 380000;
        const ZoneLoop l = pun::engine::default_loop(*take, pun::engine::read_shape(*take, shape), TrimSnap::sixteenth, 120.0, 4);
        CHECK(l.start == 282000);
        CHECK(l.end == 380000);
    }
    SECTION("at speed 2 the last bar as played is two bars of the source")
    {
        shape.mode = pun::engine::TimeMode::bars;
        shape.bars = 2.0;
        const ShapeReadout r = pun::engine::read_shape(*take, shape);
        REQUIRE(r.speed == 2.0);
        const ZoneLoop l = pun::engine::default_loop(*take, r, TrimSnap::sixteenth, 120.0, 4);
        CHECK(l.start == 192000);
        CHECK(l.end == 384000);
    }
    SECTION("ZERO-X: the start on a zero crossing")
    {
        shape.end = 380011;
        const ZoneLoop l = pun::engine::default_loop(*take, pun::engine::read_shape(*take, shape), TrimSnap::zero_x, 120.0, 4);
        CHECK(std::llabs(l.start - (380011 - 96000)) < 300);
        CHECK(pun::engine::nearest_zero_crossing(*take, l.start, 0) == l.start);
    }
    SECTION("shorter than a bar: S..E whole")
    {
        shape.start = 1000;
        shape.end = 50000;
        const ZoneLoop l = pun::engine::default_loop(*take, pun::engine::read_shape(*take, shape), TrimSnap::sixteenth, 120.0, 4);
        CHECK(l.start == 1000);
        CHECK(l.end == 50000);
    }
}

// Exact repeat -----------------------------------------------------------------

TEST_CASE("a loop repeats at the exact frame, FWD and REV, root and cached keys", "[loop][exact]")
{
    // Noise: any misplaced frame shows. No X-Fade, so the looped output is the
    // un-looped read at the looped position, bit-exactly.
    const auto sound = noise_sample(20000, 7);
    constexpr std::int64_t ls = 5000;
    constexpr std::int64_t le = 9000;
    for (const ResamplerKind kind : {ResamplerKind::sinc, ResamplerKind::linear}) {
        for (const bool cached : {false, true}) {
            for (const PlayDirection dir : {PlayDirection::forward, PlayDirection::reverse}) {
                const bool rev = dir == PlayDirection::reverse;
                INFO((kind == ResamplerKind::sinc ? "sinc" : "linear") << (cached ? ", cached" : ", root")
                                                                       << (rev ? ", REV" : ", FWD"));
                const std::uint8_t note = cached ? 64 : 60;
                auto render = [&](bool looped) {
                    Engine engine(pun::test::manual_pitch_cache({}, 0));
                    engine.set_master_limit_on(false); // timing / bit-exact MAIN: no limiter delay (issue #51)
                    engine.prepare(rate48, 128);
                    Zone z{sound};
                    z.resampler = kind;
                    z.direction = dir;
                    if (looped) {
                        z.loop = loop_of(ls, le);
                    }
                    publish(engine, z);
                    if (cached) {
                        pun::test::fill_pitch_cache(engine, {note});
                    }
                    AudioBuffer out = play(engine, 40000, {{0, Command::make_note_on(note, 1.0f)}});
                    if (looped) {
                        CHECK(engine.voices().info(0).source == (cached ? KeySource::cached : KeySource::root));
                    }
                    CHECK(engine.voices().active_voices() == (looped ? 1u : 0u));
                    return out;
                };
                const AudioBuffer plain = render(false);
                const AudioBuffer looped = render(true);
                const auto& ref = plain.channels[0];
                const auto& out = looped.channels[0];
                // Position read at output frame n, and where the plain render read it.
                std::int64_t p = rev ? 19999 : 0;
                std::size_t mismatches = 0;
                for (std::size_t n = 0; n < out.size(); ++n) {
                    const std::size_t at = static_cast<std::size_t>(rev ? 19999 - p : p);
                    mismatches += out[n] != ref[at] ? 1u : 0u;
                    p += rev ? -1 : 1;
                    if (!rev && p >= le) {
                        p -= le - ls;
                    } else if (rev && p < ls) {
                        p += le - ls;
                    }
                }
                CHECK(mismatches == 0);
            }
        }
    }
}

// Seam ---------------------------------------------------------------------

TEST_CASE("with an X-Fade the seam stays below the click threshold of #4, for root, cached and live keys",
          "[loop][seam][clicks]")
{
    // A 220 Hz sine looped over 100.5 periods: a hard seam jumps half a period.
    const auto sound = pun::test::sine_sample(220.0, rate48, 2.0, 0.5);
    constexpr std::int64_t ls = 20000;
    constexpr std::int64_t le = 20000 + 21927;
    for (const std::uint8_t note : {std::uint8_t{60}, std::uint8_t{64}, std::uint8_t{67}}) {
        for (const PlayDirection dir : {PlayDirection::forward, PlayDirection::reverse}) {
            auto render = [&](double crossfade_ms, KeySource* source) {
                Engine engine(pun::test::manual_pitch_cache({}, 0));
                engine.prepare(rate48, 128);
                Zone z{sound, loop_of(ls, le, crossfade_ms), dir};
                publish(engine, z);
                if (note == 64) {
                    pun::test::fill_pitch_cache(engine, {64}); // 67 stays live
                }
                AudioBuffer out = play(engine, 150000, {{0, Command::make_note_on(note, 1.0f)}});
                *source = engine.voices().info(0).source;
                CHECK(engine.voices().active_voices() == 1);
                return out;
            };
            KeySource source = KeySource::none;
            const AudioBuffer smooth = render(10.0, &source);
            const AudioBuffer hard = render(0.0, &source);
            INFO(source_name(source) << (dir == PlayDirection::reverse ? ", REV" : ", FWD"));
            const auto s = std::span<const float>(smooth.channels[0]);
            const auto h = std::span<const float>(hard.channels[0]);
            // Steady: the sound before it reaches the loop (FWD), or after
            // the note starts (REV: it starts at the end, above the loop).
            const std::size_t steady_from = dir == PlayDirection::forward ? 4000 : 4000;
            const std::size_t steady_to = dir == PlayDirection::forward ? 18000 : 50000;
            const double steady = max_step(s, steady_from, steady_to);
            const double amplitude = pun::test::peak(s.subspan(steady_from, steady_to - steady_from));
            const double x = 480.0;
            const double bound = steady + 1.5 * amplitude / x + 1e-6; // the crossfade's gain changes add at most this
            const std::size_t looped_from = dir == PlayDirection::forward ? 20000 : 60000;
            const double seams = max_step(s, looped_from, s.size());
            const double steady2 = max_second_difference(s, steady_from, steady_to);
            const double seams2 = max_second_difference(s, looped_from, s.size());
            const double hard_seams = max_step(h, looped_from, h.size());
            std::printf("loop seam, %s %s: max |step| %.5f (bound %.5f, steady %.5f), hard seam %.5f; "
                        "max |2nd difference| %.2fx steady\n",
                        source_name(source), dir == PlayDirection::reverse ? "REV" : "FWD", seams, bound, steady,
                        hard_seams, seams2 / steady2);
            CHECK(seams <= bound);
            CHECK(seams2 < 2.5 * steady2);
            CHECK(hard_seams > 5.0 * bound); // the same check catches a hard seam
            CHECK(pun::test::rms(s.subspan(s.size() - 20000)) > 0.2); // still looping, at level
        }
    }
}

// P-P ------------------------------------------------------------------------

TEST_CASE("P-P needs a loop: refused without one, and the zone plays forward", "[loop][pingpong]")
{
    pun::engine::SamplerZone zone;
    zone.direction = PlayDirection::ping_pong;
    REQUIRE(pun::engine::direction_refusal(zone) != nullptr);
    CHECK(std::strcmp(pun::engine::direction_refusal(zone), "P-P NEEDS LOOP") == 0);
    zone.loop.on = true;
    CHECK(pun::engine::direction_refusal(zone) == nullptr);
    zone.direction = PlayDirection::reverse;
    zone.loop.on = false;
    CHECK(pun::engine::direction_refusal(zone) == nullptr);

    const auto sound = pun::test::sine_sample(220.0, rate48, 0.5, 0.5);
    auto render = [&](PlayDirection dir) {
        Engine engine(pun::test::manual_pitch_cache({}, 0));
        engine.prepare(rate48, 128);
        Zone z{sound};
        z.direction = dir;
        publish(engine, z);
        AudioBuffer out = play(engine, 30000, {{0, Command::make_note_on(60, 1.0f)}});
        CHECK(engine.voices().active_voices() == 0); // ran out at the end
        return out;
    };
    CHECK(render(PlayDirection::ping_pong).channels == render(PlayDirection::forward).channels);
}

TEST_CASE("P-P alternates at the loop points with the 5 ms turnaround, for root, cached and live keys",
          "[loop][pingpong][clicks]")
{
    const auto sound = pun::test::sine_sample(220.0, rate48, 2.0, 0.5);
    constexpr double ls = 20000.0;
    constexpr double le = 40000.0;
    for (const std::uint8_t note : {std::uint8_t{60}, std::uint8_t{64}, std::uint8_t{67}}) {
        Engine engine(pun::test::manual_pitch_cache({}, 0));
        engine.set_master_limit_on(false); // timing / bit-exact MAIN: no limiter delay (issue #51)
        engine.prepare(rate48, 128);
        Zone z{sound, loop_of(20000, 40000, 10.0), PlayDirection::ping_pong};
        publish(engine, z);
        if (note == 64) {
            pun::test::fill_pitch_cache(engine, {64});
        }
        AudioBuffer out = play(engine, 32, {{0, Command::make_note_on(note, 1.0f)}});
        const KeySource source = engine.voices().info(0).source;
        INFO(source_name(source));
        const double turn = static_cast<double>(engine.voices().turn_frames());
        const std::int64_t lead = source == KeySource::live ? engine.voices().turn_lead() : 0;
        // Track the heard position and direction every 32 frames.
        std::vector<std::pair<double, double>> track; // (position, rate)
        while (out.channels[0].size() < 200000) {
            append(out, play(engine, 32));
            const auto v = engine.voices().info(0);
            track.emplace_back(v.position, v.rate);
        }
        int changes = 0;
        double lo = 1e9;
        double hi = -1e9;
        for (std::size_t i = 1; i < track.size(); ++i) {
            if ((track[i].second < 0.0) != (track[i - 1].second < 0.0)) {
                ++changes;
                const double p = track[i].first;
                // A turn: turn_frames() before the point, then the other way.
                if (track[i].second < 0.0) {
                    CHECK(p == Approx(le - turn).margin(40));
                } else {
                    CHECK(p == Approx(ls + turn).margin(40));
                }
            }
            if (static_cast<std::int64_t>(i) * 32 > 45000 + lead) {
                lo = std::min(lo, track[i].first);
                hi = std::max(hi, track[i].first);
            }
        }
        std::printf("P-P %s: %d turns in 200000 frames, positions %.1f..%.1f\n", source_name(source), changes, lo, hi);
        CHECK(changes >= 8);
        CHECK(lo >= ls + turn - 40); // the main read turns before the points ...
        CHECK(hi <= le - turn + 40);
        CHECK(engine.voices().active_voices() == 1);

        const auto s = std::span<const float>(out.channels[0]);
        const auto from = static_cast<std::size_t>(3000 + lead);
        const double steady = max_second_difference(s, from, 18000);
        const double turns = max_second_difference(s, 30000 + static_cast<std::size_t>(lead), s.size());
        std::printf("P-P %s turns: max |2nd difference| %.2fx steady\n", source_name(source), turns / steady);
        CHECK(turns < 2.5 * steady);
        CHECK(pun::test::rms(s.subspan(s.size() - 20000)) > 0.2);

        if (source != KeySource::live) {
            // After the first turn's crossfade: the sound read backwards from
            // the turn, bit-exactly (as a direction turn, ADR 0042).
            const auto t = static_cast<std::size_t>(le - turn);
            std::size_t mismatches = 0;
            const float* ref = source == KeySource::root ? sound->channel(0) : nullptr;
            if (ref != nullptr) {
                for (std::size_t i = static_cast<std::size_t>(turn); i < 15000; ++i) {
                    mismatches += s[t + i] != ref[t - i] ? 1u : 0u;
                }
            }
            CHECK(mismatches == 0);
        }
    }
}

// Moving the points ------------------------------------------------------------

TEST_CASE("moving the loop points while notes sound causes no glitch", "[loop][move][clicks]")
{
    const auto sound = pun::test::sine_sample(220.0, rate48, 2.0, 0.5);
    for (const PlayDirection dir : {PlayDirection::forward, PlayDirection::ping_pong}) {
        for (const std::uint8_t note : {std::uint8_t{60}, std::uint8_t{64}, std::uint8_t{67}}) {
            Engine engine(pun::test::manual_pitch_cache({}, 0));
            engine.prepare(rate48, 128);
            Zone z{sound, loop_of(20000, 60000, 10.0), dir};
            publish(engine, z);
            if (note == 64) {
                pun::test::fill_pitch_cache(engine, {64});
            }
            AudioBuffer out = play(engine, 30000, {{0, Command::make_note_on(note, 1.0f)}});
            const KeySource source = engine.voices().info(0).source;
            INFO(source_name(source) << (dir == PlayDirection::ping_pong ? ", P-P" : ", FWD"));
            // A drag of the end down, 150 frames every 64 frames, across the voice.
            for (int k = 0; k < 200; ++k) {
                z.loop.end = 60000 - 150 * k;
                append(out, publish_and_play(engine, z, 64));
            }
            // The start up and down.
            for (int k = 0; k < 100; ++k) {
                z.loop.start = 20000 + 37 * (k % 50) * (k < 50 ? 1 : -1) + (k < 50 ? 0 : 37 * 50);
                append(out, publish_and_play(engine, z, 64));
            }
            // Jumps: the loop moved away from the voice, both ways, and the X-Fade changed.
            const std::int64_t jumps[][2] = {{60000, 80000}, {5000, 12000}, {30000, 31000}, {10000, 90000}};
            for (const auto& j : jumps) {
                z.loop.start = j[0];
                z.loop.end = j[1];
                z.loop.crossfade_ms = z.loop.crossfade_ms == 10.0 ? 3.0 : 10.0;
                append(out, publish_and_play(engine, z, 3000));
            }
            append(out, play(engine, 20000));
            const auto v = engine.voices().info(0);
            CHECK(engine.voices().active_voices() == 1);
            CHECK(v.loop.start == 10000.0);
            CHECK(v.loop.end == 90000.0);
            const auto s = std::span<const float>(out.channels[0]);
            const auto lead = static_cast<std::size_t>(source == KeySource::live ? engine.voices().turn_lead() : 0);
            const double steady = max_second_difference(s, 3000 + lead, 18000);
            const double moved = max_second_difference(s, 30000, s.size());
            const double steady1 = max_step(s, 3000 + lead, 18000);
            const double moved1 = max_step(s, 30000, s.size());
            bool finite = true;
            for (const float x : s) {
                finite = finite && std::isfinite(x);
            }
            std::printf("loop moved under a %s note (%s): max |2nd difference| %.2fx steady, max |step| %.2fx\n",
                        source_name(source), dir == PlayDirection::ping_pong ? "P-P" : "FWD", moved / steady,
                        moved1 / steady1);
            CHECK(finite);
            CHECK(moved < 2.5 * steady);
            CHECK(moved1 < 1.5 * steady1);
            CHECK(pun::test::rms(s.subspan(s.size() - 10000)) > 0.2);
        }
    }
}

TEST_CASE("a speed change keeps the loop on the same source frames; sounding notes keep theirs", "[loop][shape]")
{
    EngineConfig config = pun::test::manual_pitch_cache({}, 0);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    Engine engine(config);
    engine.prepare(rate48, 128);
    const auto source = pun::test::sine_sample(220.0, rate48, 2.0, 0.5);
    auto snapshot = pun::test::sampler_snapshot(source, 60, pun::test::instant_envelope());
    snapshot->zone.source = source;
    snapshot->zone.loop = loop_of(24000, 72000, 10.0);
    snapshot->zone.shape.speed = 1.0;
    pun::engine::ProjectSnapshot base = *snapshot;
    engine.publish(std::move(snapshot));
    while (engine.render_shape_next()) {
    }
    (void)play(engine, 128, {{0, Command::make_note_on(60, 1.0f)}});
    CHECK(engine.voices().loop().start == 24000.0);
    CHECK(engine.voices().loop().end == 72000.0);
    const auto first = engine.voices().info(0);
    REQUIRE(first.stage != pun::engine::AmpEnvelope::Stage::idle);

    base.zone.shape.speed = 2.0;
    engine.publish(std::make_unique<pun::engine::ProjectSnapshot>(base));
    REQUIRE(engine.render_shape_next());
    (void)play(engine, 128, {{0, Command::make_note_on(60, 1.0f)}});
    const LoopPoints now = engine.voices().loop();
    CHECK(now.start == Approx(12000.0).margin(1.0));
    CHECK(now.end == Approx(36000.0).margin(1.0));
    CHECK(now.crossfade == Approx(480.0)); // the X-Fade is time, not source frames
    CHECK(engine.voices().info(0).loop.start == 24000.0); // the old sound, its old loop
    CHECK(engine.voices().info(1).loop.start == now.start);
    std::vector<Event> events;
    (void)play(engine, 100000, {}, 1, BlockSizes::fixed(128), &events);
    CHECK(engine.voices().active_voices() == 2);
    CHECK(engine.voices().info(1).position >= now.start);
    CHECK(engine.voices().info(1).position < now.end);
    CHECK(engine.voices().info(0).position >= 24000.0);
    CHECK(engine.voices().info(0).position < 72000.0);
}

TEST_CASE("a live looped voice's heard position wraps with its input; a looped voice ends by its release",
          "[loop][live][playhead]")
{
    const auto sound = pun::test::sine_sample(220.0, rate48, 1.0, 0.5);
    Engine engine(pun::test::manual_pitch_cache({}, 0));
    engine.prepare(rate48, 128);
    AmpEnvelopeSettings amp = pun::test::instant_envelope();
    amp.release_seconds = 0.01;
    Zone z{sound, loop_of(10000, 20000, 10.0)};
    z.amp = amp;
    publish(engine, z);
    std::vector<Event> events;
    (void)play(engine, 120000, {{0, Command::make_note_on(67, 1.0f)}}, 1, BlockSizes::fixed(128), &events);
    REQUIRE(engine.voices().info(0).source == KeySource::live);
    double lo = 1e9;
    double hi = -1e9;
    for (const Event& e : events) {
        if (e.type == EventType::voice_position && e.payload.voice_position.count == 1 && e.sample_time > 25000) {
            lo = std::min(lo, e.payload.voice_position.position);
            hi = std::max(hi, e.payload.voice_position.position);
        }
    }
    CHECK(lo >= 10000.0);
    CHECK(lo < 10500.0);
    CHECK(hi < 20000.0);
    CHECK(hi > 19500.0);
    CHECK(engine.voices().active_voices() == 1);
    (void)play(engine, 3000, {{0, Command::make_note_off(67)}});
    CHECK(engine.voices().active_voices() == 0);
}

// Determinism and real time ---------------------------------------------------

TEST_CASE("loops and P-P are bit-identical for any block sizes", "[loop][determinism]")
{
    const auto sound = Sample::make_stereo(44100.0, pun::test::sine_wave(220.0, 44100.0, 30000, 0.4),
                                           pun::test::sine_wave(330.0, 44100.0, 30000, 0.4));
    auto render = [&](BlockSizes blocks) {
        Engine engine(pun::test::manual_pitch_cache({}, 0));
        engine.prepare(rate48, 512);
        Zone z{sound, loop_of(8000, 20000, 10.0)};
        z.amp = AmpEnvelopeSettings{};
        publish(engine, z);
        pun::test::fill_pitch_cache(engine, {64});
        AudioBuffer out = play(engine, 6000,
                               {{10, Command::make_note_on(64, 0.9f)}, // cached
                                {333, Command::make_note_on(55, 0.7f)}, // live
                                {1000, Command::make_note_on(60, 0.5f)}},
                               2, blocks);
        // Changes land on block starts, so render to the same frames each time.
        const std::int64_t moves[][2] = {{9000, 19000}, {9000, 15000}, {12000, 14000}, {5000, 25000}};
        for (const auto& m : moves) {
            z.loop.start = m[0];
            z.loop.end = m[1];
            publish(engine, z);
            append(out, play(engine, 2500, {}, 2, blocks));
        }
        z.direction = PlayDirection::ping_pong;
        publish(engine, z);
        append(out, play(engine, 20000, {}, 2, blocks));
        z.direction = PlayDirection::reverse;
        publish(engine, z);
        append(out, play(engine, 10000, {}, 2, blocks));
        z.loop.on = false;
        publish(engine, z);
        append(out, play(engine, 30000, {}, 2, blocks));
        return out;
    };
    const AudioBuffer a = render(BlockSizes::fixed(512));
    const AudioBuffer b = render(BlockSizes::random(1, 512, 77));
    const AudioBuffer c = render(BlockSizes::fixed(1));
    CHECK(a.channels == b.channels);
    CHECK(a.channels == c.channels);
    CHECK(pun::test::rms(a.channels[0]) > 0.05);
}

TEST_CASE("64 looping voices, live ones included, with P-P and moving points run under the audio-thread guard",
          "[loop][realtime][rt-guard]")
{
    ViolationLog log;
    EngineConfig config = pun::test::manual_pitch_cache({}, 0);
    config.violation_handler = &ViolationLog::record;
    config.violation_context = &log;
    Engine engine(config);
    engine.prepare(rate48, 128);
    const auto sound = Sample::make_stereo(44100.0, pun::test::sine_wave(440.0, 44100.0, 22050, 0.02),
                                           pun::test::sine_wave(445.0, 44100.0, 22050, 0.02));
    Zone z{sound, loop_of(4000, 12000, 10.0)};
    z.root = 100;
    z.amp = AmpEnvelopeSettings{};
    publish(engine, z);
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
    for (int i = 0; i < 40; ++i) {
        z.loop.start = 3000 + (i * 397) % 4000;
        z.loop.end = 9000 + (i * 811) % 9000;
        z.direction = i % 3 == 0 ? PlayDirection::ping_pong : i % 3 == 1 ? PlayDirection::reverse : PlayDirection::forward;
        z.loop.on = i % 7 != 6;
        publish(engine, z);
        (void)play(engine, 300 + (i % 4) * 97, {}, 2, BlockSizes::random(1, 128, 6 + i), &events);
    }
    z.loop.on = true;
    publish(engine, z);
    (void)play(engine, 40000, {}, 2, BlockSizes::random(1, 128, 99), &events);
    CHECK(engine.voices().active_voices() == 64); // all still looping
    CHECK(engine.voices().live_shifters_in_use() > 0);
    CHECK(log.total() == 0);
}
