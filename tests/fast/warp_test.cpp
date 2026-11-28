// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// WARP (issue #190, ADR 0209, 0213, 0216): warp markers pin frames of a
// sound to beats of its BARS length; with KEEP PITCH the trim is stretched
// piece by piece between them, so a loosely played take locks to the grid.
// AUTO WARP puts the markers on the detected hits, snapped to the nearest
// 1/16. Markers out of order, outside S-E or the bars, or too steep are
// refused, and say why. Loops (and slices) map through the warp map. The
// markers round trip through the set state; exports stay deterministic;
// the audio thread never allocates or locks through a warped sound.

#include "support/offline_render.hpp"
#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/command.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/loop.hpp>
#include <pun/engine/set_state.hpp>
#include <pun/engine/sound_stretcher.hpp>
#include <pun/engine/warp.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <span>
#include <string>
#include <utility>
#include <vector>

using namespace pun::engine;

namespace {

constexpr double rate = 48000.0;
constexpr double ms = rate / 1000.0;

EngineConfig manual_config()
{
    EngineConfig config = pun::test::manual_pitch_cache({}, 0);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    return config;
}

// A noise hit at `at`: a sharp first frame, 40 ms of decaying noise.
void add_hit(std::vector<float>& v, std::int64_t at, std::uint32_t seed)
{
    for (std::size_t i = 0; i < 1920 && static_cast<std::size_t>(at) + i < v.size(); ++i) {
        seed = seed * 1664525u + 1013904223u;
        const float noise = static_cast<float>(seed >> 8) / 8388608.0f - 1.0f;
        const float env = 0.8f * static_cast<float>(std::exp(-static_cast<double>(i) / 480.0));
        v[static_cast<std::size_t>(at) + i] += i == 0 ? 0.8f : env * noise;
    }
}

// A quiet 110 Hz tone, `frames` long, with hits at `hits`.
std::shared_ptr<const Sample> hits_over_tone(std::size_t frames, std::span<const std::int64_t> hits)
{
    std::vector<float> v = pun::test::sine_wave(110.0, rate, frames, 0.05);
    std::uint32_t seed = 7;
    for (const std::int64_t h : hits) {
        add_hit(v, h, seed += 101);
    }
    return Sample::make_mono(rate, v);
}

// The loosely played loop: 2 bars of eighths at 120 BPM played 2 % slow
// (4.08 s), every hit after the first 10-30 ms off its line, early or late.
constexpr double loose_offsets_ms[16] = {0.0,   12.0, -18.0, 25.0, -10.0, 30.0, -22.0, 15.0,
                                         -28.0, 20.0, -14.0, 27.0, -11.0, 16.0, -24.0, 19.0};
constexpr std::size_t loose_frames = 195840; // 4.08 s

std::vector<std::int64_t> loose_hits()
{
    std::vector<std::int64_t> hits;
    for (int k = 0; k < 16; ++k) {
        hits.push_back(std::llround(k * 12000.0 * 1.02 + loose_offsets_ms[k] * ms));
    }
    return hits;
}

SoundShape bars_shape(double bars, bool keep_pitch = true)
{
    SoundShape s;
    s.mode = TimeMode::bars;
    s.bars = bars;
    s.tempo_bpm = 120.0;
    s.keep_pitch = keep_pitch;
    return s;
}

std::unique_ptr<ProjectSnapshot> shaped(std::shared_ptr<const Sample> source, const SoundShape& shape)
{
    auto s = pun::test::sampler_snapshot(nullptr, 60, pun::test::instant_envelope());
    s->zone.source = std::move(source);
    s->zone.shape = shape;
    return s;
}

std::int64_t first_above(const Sample& s, std::int64_t from, float threshold)
{
    for (std::int64_t i = std::max<std::int64_t>(from, 0); i < s.frames(); ++i) {
        if (std::abs(s.channel(0)[i]) > threshold) {
            return i;
        }
    }
    return -1;
}

// The largest distance (ms) between each expected frame and the hit found
// from 60 ms before it.
double worst_hit_ms(const Sample& s, std::span<const double> expected)
{
    double worst = 0.0;
    for (const double e : expected) {
        const std::int64_t at = first_above(s, std::llround(e - 60.0 * ms), 0.4f);
        if (at < 0) {
            return std::numeric_limits<double>::infinity();
        }
        worst = std::max(worst, std::abs(static_cast<double>(at) - e) / ms);
    }
    return worst;
}

bool same_audio(const Sample& a, const Sample& b)
{
    if (a.frames() != b.frames() || a.channel_count() != b.channel_count()) {
        return false;
    }
    for (std::uint32_t c = 0; c < a.channel_count(); ++c) {
        if (!std::equal(a.channel(c), a.channel(c) + a.frames(), b.channel(c))) {
            return false;
        }
    }
    return true;
}

} // namespace

TEST_CASE("warp: AUTO WARP lands a loosely played loop on the grid", "[warp][stretch]")
{
    const std::vector<std::int64_t> hits = loose_hits();
    const auto take = hits_over_tone(loose_frames, hits);
    SoundShape shape = bars_shape(2.0);
    const ShapeReadout plain = read_shape(*take, shape);
    REQUIRE(plain.stretch);
    REQUIRE(plain.frames == 192000);
    REQUIRE(plain.beats == 8.0);
    std::vector<double> grid; // every eighth of the 2 bars, after the first
    for (int k = 1; k < 16; ++k) {
        grid.push_back(k * 12000.0);
    }

    const AutoWarpResult auto_markers = auto_warp(*take, shape);
    CHECK(auto_markers.hits == 15);
    CHECK(auto_markers.dropped == 0);
    REQUIRE(auto_markers.markers.size() == 15);
    double worst_source_ms = 0.0;
    for (std::size_t i = 0; i < auto_markers.markers.size(); ++i) {
        const WarpMarker& m = auto_markers.markers[i];
        CHECK(m.beat == 0.5 * static_cast<double>(i + 1)); // its eighth
        worst_source_ms = std::max(worst_source_ms, std::abs(static_cast<double>(m.source - hits[i + 1])) / ms);
    }
    std::printf("auto warp: 15 markers, at most %.2f ms from the hits in the take\n", worst_source_ms);
    CHECK(worst_source_ms <= 1.0);

    // Through the engine: tape-style first, then the warped copy.
    shape.warp.set_markers(auto_markers.markers);
    Engine engine(manual_config());
    engine.prepare(rate, 128);
    engine.publish(0, shaped(take, shape));
    REQUIRE(engine.render_shape_next(0, SoundSlot::a));
    REQUIRE(engine.render_stretch_next(0, SoundSlot::a));
    const Engine::ShapeStatus status = engine.shape_status(0, SoundSlot::a);
    CHECK(status.up_to_date);
    CHECK(status.playing.warped());
    CHECK(status.playing.warp.count == 15);
    const auto warped = engine.playing_sound(0, SoundSlot::a);
    REQUIRE(warped != nullptr);
    CHECK(warped->frames() == 192000);

    // Before: the uniform stretch keeps the take's timing (10-30 ms off).
    const auto uniform = render_stretched_shape(*take, plain);
    const double before = worst_hit_ms(*uniform, grid);
    const double after = worst_hit_ms(*warped, grid);
    std::printf("auto warp: hits off the grid by at most %.2f ms before, %.3f ms after\n", before, after);
    CHECK(before >= 9.0);
    CHECK(after <= 2.0);
}

TEST_CASE("warp: AUTO WARP drops hits on S's or E's line and colliding hits", "[warp]")
{
    // 1 bar at 120 BPM (2 s): hits on the 1/16 lines 2 and 8, two that both
    // snap to line 4 (the nearer keeps it), one near E's line.
    const std::vector<std::int64_t> hits = {std::llround(2 * 6000 + 8 * ms), std::llround(4 * 6000 - 40 * ms),
                                            std::llround(4 * 6000 + 20 * ms), std::llround(8 * 6000 - 5 * ms),
                                            std::llround(16 * 6000 - 25 * ms)};
    const auto take = hits_over_tone(96000, hits);
    const AutoWarpResult r = auto_warp(*take, bars_shape(1.0));
    CHECK(r.hits == 5);
    CHECK(r.dropped == 2);
    REQUIRE(r.markers.size() == 3);
    CHECK(r.markers[0].beat == 0.5);
    CHECK(r.markers[1].beat == 1.0);
    CHECK(std::abs(r.markers[1].source - hits[2]) <= 48); // the nearer of the two
    CHECK(r.markers[2].beat == 2.0);
    // No hits: no markers.
    CHECK(auto_warp(*pun::test::sine_sample(220.0, rate, 2.0, 0.5), bars_shape(1.0)).markers.empty());
}

TEST_CASE("warp: markers set by hand pin frames to beats", "[warp][stretch]")
{
    // 2 s, 1 bar: hits at 0.3 s, 0.9 s and 1.6 s, pinned to beats 1, 2 and 3.
    const std::vector<std::int64_t> hits = {14400, 43200, 76800};
    const auto take = hits_over_tone(96000, hits);
    SoundShape shape = bars_shape(1.0);
    const std::vector<WarpMarker> markers = {{14400, 1.0}, {43200, 2.0}, {76800, 3.0}};
    shape.warp.set_markers(markers);
    const ShapeReadout r = read_shape(*take, shape);
    // At speed 1 too: the warp needs the stretch.
    CHECK(r.speed == 1.0);
    CHECK(r.stretch);
    CHECK(r.warped());
    CHECK_FALSE(r.as_is);
    CHECK(r.semitones == 0.0);
    REQUIRE(r.warp.count == 3);
    CHECK(shaped_frame(r, 14400.0) == 24000.0);
    CHECK(shaped_frame(r, 43200.0) == 48000.0);
    CHECK(shaped_frame(r, 76800.0) == 72000.0);
    CHECK(shaped_frame(r, 0.0) == 0.0);
    CHECK(shaped_frame(r, 96000.0) == 96000.0);
    CHECK(shaped_frame(r, 7200.0) == 12000.0); // halfway to the first marker
    const TimeMap map = stretch_map(r, 96000);
    CHECK(map.points().size() == 5);
    CHECK(map.output_frames() == 96000);

    const auto copy = render_stretched_shape(*take, r);
    REQUIRE(copy != nullptr);
    CHECK(copy->frames() == 96000);
    const double beats[] = {24000.0, 48000.0, 72000.0};
    const double worst = worst_hit_ms(*copy, beats);
    std::printf("warp by hand: hits within %.3f ms of their beats\n", worst);
    CHECK(worst <= 0.5);
    // The tape-style stand-in has no warp.
    CHECK_FALSE(r.tape().warped());
    CHECK(r.tape().warp.empty());
    CHECK_FALSE(r.same_render(r.tape()));
    // Another beat is another render.
    SoundShape moved = shape;
    moved.warp.points[1].beat = 2.25;
    CHECK_FALSE(read_shape(*take, moved).same_render(r));

    // Kept but unused: KEEP PITCH off, or another time mode.
    shape.keep_pitch = false;
    const ShapeReadout tape = read_shape(*take, shape);
    CHECK_FALSE(tape.stretch);
    CHECK(tape.warp.empty());
    CHECK(tape.as_is);
    shape.keep_pitch = true;
    shape.mode = TimeMode::speed;
    shape.speed = 1.5;
    CHECK_FALSE(read_shape(*take, shape).stretch);
    CHECK(read_shape(*take, shape).warp.empty());
    CHECK(shape.warp.count == 3);
}

TEST_CASE("warp: invalid markers are refused, and say why", "[warp]")
{
    const auto take = hits_over_tone(96000, std::vector<std::int64_t>{});
    SoundShape shape = bars_shape(1.0); // 4 beats over 96000 frames
    shape.start = 4800;
    shape.end = 91200;
    const std::vector<WarpMarker> given = {
        {48000, 2.0},                                    // 0: in use
        {30000, 1.0},                                    // 1: in use (any order given)
        {40000, 2.5},                                    // 2: out of order (after 2.0 by beat, before by frame)
        {2000, 0.5},                                     // 3: before S
        {91200, 3.9},                                    // 4: at E
        {60000, 4.0},                                    // 5: past the bars
        {62000, std::numeric_limits<double>::quiet_NaN()}, // 6: not a beat
        {48001, 2.001},                                  // 7: too steep (a frame for 1/1000 beat)
        {80000, 3.0},                                    // 8: in use
        {48000, 2.0},                                    // 9: a repeat: out of order
        {-5, 1.0},                                       // 10: before S
    };
    const WarpTidy t = tidy_warp(given, *take, shape);
    REQUIRE(t.kept.size() == 3);
    CHECK(t.kept[0] == WarpMarker{30000, 1.0});
    CHECK(t.kept[1] == WarpMarker{48000, 2.0});
    CHECK(t.kept[2] == WarpMarker{80000, 3.0});
    std::vector<std::pair<std::size_t, WarpRefusal>> why;
    for (const WarpTidy::Refused& r : t.refused) {
        CHECK(r.marker.source == given[r.index].source); // (the NaN beat equals nothing)
        why.emplace_back(r.index, r.why);
    }
    const std::vector<std::pair<std::size_t, WarpRefusal>> expected = {
        {2, WarpRefusal::not_increasing}, {3, WarpRefusal::outside_trim},  {4, WarpRefusal::outside_trim},
        {5, WarpRefusal::outside_bars},   {6, WarpRefusal::not_finite},    {7, WarpRefusal::too_steep},
        {9, WarpRefusal::not_increasing}, {10, WarpRefusal::outside_trim},
    };
    CHECK(why == expected);
    CHECK(std::string(warp_refusal_name(WarpRefusal::not_increasing)) == "OUT OF ORDER");

    // read_shape uses the same rule: the shape keeps every marker, the
    // readout only those in use.
    shape.warp.set_markers(given);
    const ShapeReadout r = read_shape(*take, shape);
    CHECK(shape.warp.count == given.size());
    REQUIRE(r.warp.count == 3);
    CHECK(std::ranges::equal(r.warp.markers(), t.kept));

    // The most markers that increase win over the first one given.
    const std::vector<WarpMarker> one_wrong = {{20000, 3.5}, {30000, 1.0}, {40000, 1.5}, {50000, 2.0}};
    const WarpTidy most = tidy_warp(one_wrong, *take, shape);
    CHECK(most.kept.size() == 3);
    REQUIRE(most.refused.size() == 1);
    CHECK(most.refused[0].index == 0);

    // Too many: the first 64 in use; the rest refused.
    std::vector<WarpMarker> many;
    for (int i = 1; i <= 70; ++i) {
        many.push_back({4800 + i * 1200, i * 0.05});
    }
    const WarpTidy capped = tidy_warp(many, *take, shape);
    CHECK(capped.kept.size() == WarpMarkers::capacity);
    REQUIRE(capped.refused.size() == 6);
    CHECK(capped.refused.front().why == WarpRefusal::too_many);
    CHECK(capped.refused.front().index == 64);

    // A trim moved past a marker: unused, still kept in the shape.
    shape.warp.set_markers(t.kept);
    shape.end = 70000;
    const ShapeReadout shorter = read_shape(*take, shape);
    CHECK(shorter.warp.count == 2);
    CHECK(shape.warp.count == 3);
}

TEST_CASE("warp: loop points map through the warp map", "[warp][loop]")
{
    // Hits at 0.3 s and 1.6 s pinned to beats 1 and 3 of 1 bar; the loop
    // between them lands on those beats.
    const std::vector<std::int64_t> hits = {14400, 76800};
    const auto take = hits_over_tone(96000, hits);
    SoundShape shape = bars_shape(1.0);
    const std::vector<WarpMarker> markers = {{14400, 1.0}, {76800, 3.0}};
    shape.warp.set_markers(markers);
    ZoneLoop loop;
    loop.on = true;
    loop.start = 14400;
    loop.end = 76800;
    loop.crossfade_ms = 0.0;

    Engine engine(manual_config());
    engine.prepare(rate, 128);
    auto snap = shaped(take, shape);
    snap->zone.loop = loop;
    engine.publish(0, std::move(snap));
    REQUIRE(engine.render_shape_next(0, SoundSlot::a));
    const auto tape = engine.playing_sound(0, SoundSlot::a);
    const ShapeReadout tape_shape = engine.shape_status(0, SoundSlot::a).playing;
    REQUIRE(engine.render_stretch_next(0, SoundSlot::a));
    const auto warped = engine.playing_sound(0, SoundSlot::a);
    const ShapeReadout warped_shape = engine.shape_status(0, SoundSlot::a).playing;
    REQUIRE(warped_shape.warped());

    // Tape-style (speed 1, no warp): the source's frames.
    const LoopPoints a = resolve_loop(loop, *tape, tape_shape, true);
    CHECK(a.start == 14400.0);
    CHECK(a.end == 76800.0);
    // Warped: the beats.
    const LoopPoints b = resolve_loop(loop, *warped, warped_shape, true);
    CHECK(b.start == 24000.0);
    CHECK(b.end == 72000.0);
    // A point between markers maps along its piece.
    ZoneLoop mid = loop;
    mid.start = 45600; // halfway between the hits
    CHECK(resolve_loop(mid, *warped, warped_shape, true).start == 48000.0);
    // And the hits are there in the copy.
    const double at[] = {b.start, b.end};
    CHECK(worst_hit_ms(*warped, at) <= 0.5);

    // Played looped: the note wraps from beat 3 back to beat 1, so the hit
    // at beat 1 comes round every 2 beats (1 s).
    pun::test::OfflineRenderOptions options;
    options.channels = 1;
    options.script = {{engine.sample_time(), Command::make_note_on(60, 1.0f)}};
    const auto out = pun::test::render_seconds(engine, 2.6, options);
    const auto played = Sample::make_mono(rate, out.channels[0]);
    // MAIN comes out output_latency() frames late (the master limiter).
    const auto late = static_cast<double>(engine.output_latency());
    const double expected[] = {24000.0 + late, 72000.0 + late, 120000.0 + late};
    const double worst = worst_hit_ms(*played, expected);
    std::printf("warp loop: played hits within %.3f ms of the loop's beats\n", worst);
    CHECK(worst <= 0.5);
}

TEST_CASE("warp: slices map through the warp map", "[warp][slices]")
{
    // A slice on the hit at 0.9 s, pinned to beat 2: SLICES plays it from
    // beat 2 of the warped copy, the hit first.
    const std::vector<std::int64_t> hits = {43200};
    const auto take = hits_over_tone(96000, hits);
    SoundShape shape = bars_shape(1.0);
    const std::vector<WarpMarker> markers = {{43200, 2.0}};
    shape.warp.set_markers(markers);
    Engine engine(manual_config());
    engine.prepare(rate, 128);
    auto snap = shaped(take, shape);
    snap->zone.slices.play = PlayMode::slices;
    const std::vector<std::int64_t> starts = {0, 43200};
    snap->zone.slices.set_markers(starts);
    engine.publish(0, std::move(snap));
    while (engine.render_shape_next()) {
    }
    REQUIRE(engine.shape_status(0, SoundSlot::a).playing.warped());
    pun::test::OfflineRenderOptions options;
    options.channels = 1;
    options.script = {{engine.sample_time(), Command::make_note_on(61, 1.0f)}}; // slice 2
    const auto out = pun::test::render_seconds(engine, 0.2, options);
    const auto played = Sample::make_mono(rate, out.channels[0]);
    const std::int64_t at = first_above(*played, 0, 0.4f);
    CHECK(at >= 0);
    CHECK(at - static_cast<std::int64_t>(engine.output_latency()) <= 2); // the slice starts on the hit
}

TEST_CASE("warp: markers round trip through the set state; none render as before", "[warp][sets]")
{
    const std::vector<std::int64_t> hits = {14400, 43200, 76800};
    const auto take = hits_over_tone(96000, hits);
    SoundShape shape = bars_shape(1.0);
    const std::vector<WarpMarker> markers = {{14400, 1.0}, {43200, 2.0}, {76800, 3.25}};
    shape.warp.set_markers(markers);
    Engine engine(manual_config());
    engine.prepare(rate, 128);
    auto snap = shaped(take, shape);
    snap->zone.b.source = take;
    snap->zone.b.shape = bars_shape(1.0); // B without markers
    engine.publish(0, std::move(snap));
    while (engine.render_shape_next()) {
    }
    const SetState set = engine.capture_set();
    CHECK(set.tracks[0].a.shape.warp.count == 3);
    CHECK(std::ranges::equal(set.tracks[0].a.shape.warp.markers(), markers));
    CHECK(set.tracks[0].b.shape.warp.empty());

    Engine other(manual_config());
    other.prepare(rate, 128);
    REQUIRE(other.restore_set(set));
    while (other.render_shape_next()) {
    }
    CHECK(other.track_zone(0)->shape.warp == shape.warp);
    CHECK(other.shape_status(0, SoundSlot::a).playing.warped());
    CHECK(same_audio(*other.playing_sound(0, SoundSlot::a), *engine.playing_sound(0, SoundSlot::a)));
    // B (no markers, speed 1): played as is, as before warp existed.
    CHECK_FALSE(other.shape_status(0, SoundSlot::b).playing.stretch);
    CHECK(other.playing_sound(0, SoundSlot::b) == take);

    // Markers that can never be used are dropped as the set opens.
    SetState bad = set;
    bad.tracks[0].a.shape.warp.points[1].beat = std::numeric_limits<double>::infinity();
    bad.tracks[0].a.shape.warp.points[2].source = -10;
    REQUIRE(other.restore_set(bad));
    CHECK(other.track_zone(0)->shape.warp.count == 1);
}

TEST_CASE("warp: the warped copy renders bit for bit the same every time", "[warp][stretch]")
{
    const std::vector<std::int64_t> hits = loose_hits();
    const auto take = hits_over_tone(loose_frames, hits);
    SoundShape shape = bars_shape(2.0);
    shape.warp.set_markers(auto_warp(*take, shape).markers);
    REQUIRE(auto_warp(*take, shape).markers == std::vector<WarpMarker>(shape.warp.markers().begin(),
                                                                       shape.warp.markers().end()));
    const ShapeReadout r = read_shape(*take, shape);
    const auto a = render_stretched_shape(*take, r);
    const auto b = render_stretched_shape(*take, r);
    REQUIRE(a != nullptr);
    REQUIRE(b != nullptr);
    CHECK(same_audio(*a, *b));
    // And not the uniform stretch.
    shape.warp = WarpMarkers{};
    const auto plain = render_stretched_shape(*take, read_shape(*take, shape));
    CHECK_FALSE(same_audio(*a, *plain));
}

TEST_CASE("warp: notes over a warped copy's swap and moved markers don't allocate or lock",
          "[warp][realtime][rt-guard]")
{
    pun::test::ViolationLog log;
    EngineConfig config = manual_config();
    config.violation_handler = &pun::test::ViolationLog::record;
    config.violation_context = &log;
    Engine engine(config);
    engine.prepare(rate, 128);
    const std::vector<std::int64_t> hits = {6000, 18000, 30000};
    const auto take = hits_over_tone(48000, hits);
    SoundShape shape = bars_shape(0.5); // 1 s, 2 beats
    shape.warp.set_markers(std::vector<WarpMarker>{{6000, 0.5}, {18000, 1.0}, {30000, 1.5}});
    auto snap = shaped(take, shape);
    snap->zone.loop.on = true;
    snap->zone.loop.start = 6000;
    snap->zone.loop.end = 30000;
    engine.publish(0, std::move(snap));
    REQUIRE(engine.render_shape_next(0, SoundSlot::a));
    const double beats[] = {0.25, 0.5, 0.75, 0.5};
    for (int round = 0; round < 4; ++round) {
        pun::test::OfflineRenderOptions options;
        options.blocks = pun::test::BlockSizes::random(1, 128, 11 + round);
        const std::int64_t t0 = engine.sample_time();
        for (std::uint8_t k = 0; k < 8; ++k) {
            options.script.push_back({t0 + k * 300, Command::make_note_on(static_cast<std::uint8_t>(56 + k), 0.5f)});
            options.script.push_back({t0 + 4000 + k * 500, Command::make_note_off(static_cast<std::uint8_t>(56 + k))});
        }
        (void)pun::test::render_offline(engine, 6000, options);
        // Between blocks, as from the worker: the warped copy swaps in.
        (void)engine.render_stretch_next(0, SoundSlot::a);
        (void)pun::test::render_offline(engine, 2000, {});
        // A marker moved: re-rendered, tape-style until then.
        auto next = shaped(take, shape);
        next->zone.shape.warp.points[0].beat = beats[round];
        next->zone.loop = engine.track_zone(0)->loop;
        engine.publish(0, std::move(next));
        (void)engine.render_shape_next(0, SoundSlot::a);
    }
    (void)engine.render_stretch_next(0, SoundSlot::a);
    (void)pun::test::render_offline(engine, 4000, {});
    CHECK(log.total() == 0);
}
