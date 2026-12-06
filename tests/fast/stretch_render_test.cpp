// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// KEEP PITCH (issue #188, ADR 0209, 0213): BARS with KEEP PITCH plays the
// trim time-stretched to the bars' length, rendered in the background. An
// old set (KEEP PITCH off) renders bit for bit as before; the stretched copy
// keeps the pitch at the bars' length; tape-style plays until it is ready
// (STRETCHING); a tempo change re-renders (tape-style at the new tempo
// first); the pitch cache's keys are made from the stretched copy; loops land
// on the same frames; a newer change cancels an older render; exports are
// deterministic; and the audio thread never allocates or locks through it.

#include "support/offline_render.hpp"
#include "support/platform_hash.hpp"
#include "support/realtime_stress.hpp"
#include "support/signal_analysis.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/clip.hpp>
#include <pun/engine/command.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/export_render.hpp>
#include <pun/engine/loop.hpp>
#include <pun/engine/scene.hpp>
#include <pun/engine/set_state.hpp>
#include <pun/engine/sound_stretcher.hpp>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <span>
#include <thread>
#include <vector>

using namespace pun::engine;

namespace {

constexpr double rate = 48000.0;
constexpr double tone = 220.0;

EngineConfig manual_config()
{
    EngineConfig config = pun::test::manual_pitch_cache({}, 0);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    return config;
}

// 4 s of a 220 Hz sine: 2 bars at 120 BPM.
std::shared_ptr<const Sample> two_bar_tone()
{
    return pun::test::sine_sample(tone, rate, 4.0, 0.5);
}

SoundShape bars_shape(double bars, bool keep_pitch, double tempo = 120.0)
{
    SoundShape s;
    s.mode = TimeMode::bars;
    s.bars = bars;
    s.tempo_bpm = tempo;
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

double peak_hz(const Sample& s)
{
    const auto n = static_cast<std::size_t>(s.frames());
    const std::span<const float> mid(s.channel(0) + n / 4, n / 2);
    return pun::test::peak_frequency(mid, s.sample_rate(), 50.0, 2000.0);
}

double peak_hz(std::span<const float> audio)
{
    return pun::test::peak_frequency(audio.subspan(audio.size() / 4, audio.size() / 2), rate, 50.0, 2000.0);
}

double cents(double measured, double expected)
{
    return pun::test::cents_between(measured, expected);
}

// The engine's output for note 60 (the root: the sound as is), `seconds` long.
pun::test::AudioBuffer play_root(Engine& engine, double seconds = 0.5)
{
    pun::test::OfflineRenderOptions options;
    options.channels = 1;
    options.script = {{engine.sample_time(), Command::make_note_on(60, 1.0f)}};
    auto out = pun::test::render_seconds(engine, seconds, options);
    pun::test::OfflineRenderOptions off;
    off.channels = 1;
    off.script = {{engine.sample_time(), Command::make_note_off(60)}};
    (void)pun::test::render_seconds(engine, 0.05, off);
    return out;
}

ClipNote note(std::uint8_t pitch, ClipTick start, ClipTick length)
{
    ClipNote n;
    n.pitch = pitch;
    n.start = start;
    n.length = length;
    n.velocity = 100;
    return n;
}

std::shared_ptr<const Sample> tone_and_clicks()
{
    std::vector<float> v = pun::test::sine_wave(220.0, rate, 96000);
    for (std::size_t i = 0; i < v.size(); i += 12000) {
        v[i] += 0.8f;
    }
    return Sample::make_mono(rate, v);
}

// Two tracks with BARS sounds (one looped, one trimmed) and a clip on each:
// the set the reference hash below was taken from on origin/main (cfd7a93),
// before KEEP PITCH existed. `keep`: KEEP PITCH on every sound.
SetState bars_set(bool keep)
{
    Engine engine(manual_config());
    engine.prepare(rate, 256);
    auto source = tone_and_clicks();
    for (std::size_t track = 0; track < 2; ++track) {
        auto snap = pun::test::sampler_snapshot(source, 57);
        snap->zone.source = source;
        snap->zone.shape = bars_shape(track == 0 ? 0.75 : 1.5, keep);
        if (track == 0) {
            snap->zone.loop.on = true;
            snap->zone.loop.start = 24000;
            snap->zone.loop.end = 72000;
        } else {
            snap->zone.shape.start = 6000;
            snap->zone.shape.end = 90000;
        }
        engine.publish(track, std::move(snap));
    }
    ClipContents c;
    c.beats = 4;
    c.notes.push_back(note(57, 0, 1920));
    c.notes.push_back(note(60, 1920, 1920));
    const ClipId a = engine.clip_store().create(c);
    const ClipId b = engine.clip_store().create(c);
    SceneContents sc;
    sc.slots = {a, b};
    const SceneId s = engine.create_scene(sc);
    REQUIRE(engine.append_chain_step(s, 0, 2));
    SetState state = engine.capture_set();
    state.transport.tempo_bpm = 120.0;
    return state;
}

struct HashSink final : ExportSink {
    bool begin(const ExportStart&) override { return true; }
    bool write(const ExportBlock& b) override
    {
        for (std::uint32_t i = 0; i < b.frames; ++i) {
            add(b.master.left[i]);
            add(b.master.right[i]);
        }
        frames += b.frames;
        return true;
    }
    void add(float f)
    {
        std::uint32_t u = 0;
        std::memcpy(&u, &f, 4);
        for (int k = 0; k < 4; ++k) {
            hash = (hash ^ ((u >> (8 * k)) & 0xffu)) * 1099511628211ull;
        }
    }
    std::uint64_t hash = 14695981039346656037ull;
    std::int64_t frames = 0;
};

HashSink export_hash(const SetState& state, ExportProgress* progress = nullptr)
{
    ExportSettings s;
    s.range = ExportRange::song();
    s.tail = ExportTail::fixed(0.2);
    s.sample_rate = rate;
    s.pitch_range_semitones = 0;
    ExportRender exporter(state, s);
    HashSink sink;
    REQUIRE(exporter.run(sink).status == ExportStatus::done);
    if (progress != nullptr) {
        *progress = exporter.progress();
    }
    return sink;
}

// The first frame at or after `from` whose magnitude passes `threshold`.
std::int64_t first_above(const Sample& s, std::int64_t from, float threshold)
{
    for (std::int64_t i = from; i < s.frames(); ++i) {
        if (std::abs(s.channel(0)[i]) > threshold) {
            return i;
        }
    }
    return -1;
}

} // namespace

TEST_CASE("stretch: an old set (KEEP PITCH off) renders bit for bit as before", "[stretch][sets]")
{
    // Taken on origin/main before issue #188, in release and debug alike.
    constexpr std::uint64_t reference = pun::test::platform_hash(12463585908307740721ull, 17615474418286769273ull, 17887875258082426397ull);
    const HashSink old = export_hash(bars_set(false));
    CHECK(old.frames == 201600);
    CHECK(old.hash == reference);
    // KEEP PITCH on: the same set sounds otherwise.
    const HashSink kept = export_hash(bars_set(true));
    CHECK(kept.frames == 201600);
    CHECK(kept.hash != reference);
}

TEST_CASE("warp: a set without warp markers renders bit for bit as before", "[stretch][warp][sets]")
{
    // Issue #190: KEEP PITCH on, no markers; taken on origin/main (fa59ba2)
    // before warp existed.
    // Android (issue #275): Bionic renders its own hash here.
    constexpr std::uint64_t reference =
        pun::test::platform_hash(6468234987368691509ull, 4564819085227792445ull, 13751899931611011761ull, 1901710598747492117ull);
    const HashSink kept = export_hash(bars_set(true));
    CHECK(kept.frames == 201600);
    CHECK(kept.hash == reference);
}

TEST_CASE("warp: an export of a warped set renders bit for bit the same", "[stretch][warp][export]")
{
    SetState set = bars_set(true);
    // Track 1 (1.5 bars, 6 beats, over source frames 6000..90000): its
    // clicks at 12000, 48000 and 84000 pinned near their uniform places.
    const std::vector<WarpMarker> markers = {{12000, 0.5}, {48000, 3.25}, {84000, 5.5}};
    set.tracks[1].a.shape.warp.set_markers(markers);
    ExportProgress p;
    const HashSink a = export_hash(set, &p);
    const HashSink b = export_hash(set);
    CHECK(a.frames == b.frames);
    CHECK(a.hash == b.hash);
    CHECK(a.hash != export_hash(bars_set(true)).hash); // the markers are heard
    CHECK(p.prepare_done > 0);
    Engine engine(manual_config());
    engine.prepare(rate, 256);
    REQUIRE(engine.restore_set(set));
    while (engine.render_shape_next()) {
    }
    CHECK(engine.shape_status(1, SoundSlot::a).playing.warped());
    CHECK(engine.shape_status(1, SoundSlot::a).playing.warp.count == 3);
}

TEST_CASE("stretch: BARS with KEEP PITCH keeps the pitch at the bars' length", "[stretch]")
{
    const auto take = two_bar_tone();
    const ShapeReadout r = read_shape(*take, bars_shape(1.0, true));
    CHECK(r.stretch);
    CHECK(r.speed == 2.0);
    CHECK(r.semitones == 0.0);
    CHECK(r.frames == 96000);
    CHECK(r.tape().semitones == 12.0);
    CHECK_FALSE(r.tape().stretch);
    CHECK_FALSE(r.same_render(r.tape()));
    // Off, at speed 1 (2 bars) or in another mode: no stretch.
    CHECK_FALSE(read_shape(*take, bars_shape(1.0, false)).stretch);
    CHECK_FALSE(read_shape(*take, bars_shape(2.0, true)).stretch);
    SoundShape speed = bars_shape(1.0, true);
    speed.mode = TimeMode::speed;
    speed.speed = 2.0;
    CHECK_FALSE(read_shape(*take, speed).stretch);

    Engine engine(manual_config());
    engine.prepare(rate, 128);
    engine.publish(0, shaped(take, bars_shape(1.0, true)));
    REQUIRE(engine.render_shape_next(0, SoundSlot::a));   // tape-style first
    REQUIRE(engine.render_stretch_next(0, SoundSlot::a)); // then the stretched copy
    CHECK_FALSE(engine.render_shape_next());

    const auto sound = engine.playing_sound(0, SoundSlot::a);
    REQUIRE(sound != nullptr);
    CHECK(sound->frames() == r.frames); // exactly 1 bar
    const double f = peak_hz(*sound);
    std::printf("stretch 2 bars -> 1: %lld frames, %+.4f cents\n", static_cast<long long>(sound->frames()),
                cents(f, tone));
    CHECK(std::abs(cents(f, tone)) <= 1.0);
    const Engine::ShapeStatus status = engine.shape_status(0, SoundSlot::a);
    CHECK(status.up_to_date);
    CHECK_FALSE(status.stretching);
    CHECK(status.playing.stretch);
    CHECK(status.stretches.renders == 1);

    // Played at the root through the engine: the source's pitch.
    const auto out = play_root(engine);
    CHECK(std::abs(cents(peak_hz(out.channels[0]), tone)) <= 1.0);
}

TEST_CASE("stretch: the sound plays tape-style and reports STRETCHING until its copy is ready", "[stretch]")
{
    Engine engine(manual_config());
    engine.prepare(rate, 128);
    engine.publish(0, shaped(two_bar_tone(), bars_shape(1.0, true)));
    CHECK(engine.playing_sound(0, SoundSlot::a) == nullptr); // a new source waits for its first render
    Engine::ShapeStatus status = engine.shape_status(0, SoundSlot::a);
    CHECK(status.stretching);
    CHECK(status.stretches.pending);

    REQUIRE(engine.render_shape_next(0, SoundSlot::a)); // the varispeed render lands first
    const auto tape = engine.playing_sound(0, SoundSlot::a);
    REQUIRE(tape != nullptr);
    CHECK(tape->frames() == 96000);
    CHECK(std::abs(cents(peak_hz(*tape), 2.0 * tone)) <= 1.0); // +12 ST, like tape
    status = engine.shape_status(0, SoundSlot::a);
    CHECK(status.stretching);
    CHECK_FALSE(status.up_to_date);
    CHECK_FALSE(status.playing.stretch);
    CHECK(status.playing.semitones == 12.0);
    CHECK(status.requested.stretch);
    CHECK(status.stretch_progress == 0.0); // waiting, not started
    const auto out = play_root(engine);
    CHECK(std::abs(cents(peak_hz(out.channels[0]), 2.0 * tone)) <= 1.0);

    REQUIRE(engine.render_stretch_next(0, SoundSlot::a));
    status = engine.shape_status(0, SoundSlot::a);
    CHECK_FALSE(status.stretching);
    CHECK(status.up_to_date);
    CHECK(engine.playing_sound(0, SoundSlot::a) != tape);
    // Back to an earlier setting and to this one again: the copy is kept
    // while the request is the same, re-rendered after it moved on.
    engine.publish(0, shaped(engine.track_zone(0)->source, bars_shape(1.0, true)));
    CHECK_FALSE(engine.render_shape_next());
    CHECK(engine.shape_status(0, SoundSlot::a).up_to_date);
    // KEEP PITCH off: tape-style, its varispeed render kept from before.
    engine.publish(0, shaped(engine.track_zone(0)->source, bars_shape(1.0, false)));
    CHECK(engine.playing_sound(0, SoundSlot::a) == tape);
    CHECK(engine.shape_status(0, SoundSlot::a).up_to_date);
    CHECK_FALSE(engine.shape_status(0, SoundSlot::a).stretching);
    CHECK_FALSE(engine.render_shape_next());
}

TEST_CASE("stretch: a tempo change re-renders, tape-style at the new tempo until the copy is ready", "[stretch]")
{
    Engine engine(manual_config());
    engine.prepare(rate, 128);
    const auto take = two_bar_tone();
    engine.publish(0, shaped(take, bars_shape(1.0, true, 100.0))); // the song's tempo, not the setting's
    engine.publish(1, shaped(take, bars_shape(1.0, false)));       // tape-style: keeps its own tempo
    CHECK(engine.track_zone(0)->shape.tempo_bpm == 120.0);
    CHECK(engine.track_zone(1)->shape.tempo_bpm == 120.0);
    while (engine.render_shape_next()) {
    }
    const auto at_120 = engine.playing_sound(0, SoundSlot::a);
    REQUIRE(at_120 != nullptr);
    CHECK(at_120->frames() == 96000);
    CHECK_FALSE(engine.follow_tempo()); // nothing new

    // 90 BPM: a bar is 2.667 s, so the 4 s sound plays 1.5x faster.
    const auto renders_1 = engine.shape_status(1, SoundSlot::a).renders.renders;
    const auto serial = engine.track_zone_serial(0);
    REQUIRE(engine.push_command(Command::make_set_tempo(90.0)));
    (void)engine.follow_tempo(); // the housekeeping thread may have done it already
    CHECK_FALSE(engine.follow_tempo());
    CHECK(engine.track_zone(0)->shape.tempo_bpm == 90.0);
    CHECK(engine.track_zone_serial(0) != serial); // the UI copies the zone again
    CHECK(engine.track_zone(1)->shape.tempo_bpm == 120.0);
    Engine::ShapeStatus status = engine.shape_status(0, SoundSlot::a);
    CHECK(status.stretching);
    CHECK(status.requested.speed == 1.5);
    CHECK(status.requested.frames == 128000);
    CHECK(engine.playing_sound(0, SoundSlot::a) == at_120); // until the tape-style render lands

    REQUIRE(engine.render_shape_next(0, SoundSlot::a));
    const auto tape = engine.playing_sound(0, SoundSlot::a);
    REQUIRE(tape != nullptr);
    CHECK(tape->frames() == 128000);
    CHECK(std::abs(cents(peak_hz(*tape), 1.5 * tone)) <= 1.0);
    CHECK(engine.shape_status(0, SoundSlot::a).stretching);

    REQUIRE(engine.render_stretch_next(0, SoundSlot::a));
    const auto at_90 = engine.playing_sound(0, SoundSlot::a);
    CHECK(at_90->frames() == 128000);
    CHECK(std::abs(cents(peak_hz(*at_90), tone)) <= 1.0);
    CHECK(engine.shape_status(0, SoundSlot::a).up_to_date);
    // The tape-style track was not touched.
    CHECK(engine.shape_status(1, SoundSlot::a).renders.renders == renders_1);
    CHECK(engine.shape_status(1, SoundSlot::a).up_to_date);
    CHECK_FALSE(engine.render_shape_next());

    // A set opened at another tempo: its sounds follow it as published.
    SetState set = engine.capture_set();
    CHECK(set.tracks[0].a.shape.tempo_bpm == 90.0);
    CHECK(set.tracks[0].a.shape.keep_pitch);
    set.transport.tempo_bpm = 160.0; // a bar is 1.5 s
    REQUIRE(engine.restore_set(set));
    CHECK(engine.track_zone(0)->shape.tempo_bpm == 160.0);
    CHECK(engine.shape_status(0, SoundSlot::a).requested.frames == 72000);
}

TEST_CASE("stretch: the pitch cache's keys are made from the stretched copy", "[stretch][pitch-cache]")
{
    Engine engine(manual_config());
    engine.prepare(rate, 128);
    engine.publish(0, shaped(two_bar_tone(), bars_shape(1.0, true)));
    REQUIRE(engine.render_shape_next(0, SoundSlot::a));
    const double fifth = std::exp2(7.0 / 12.0);
    (void)pun::test::fill_pitch_cache(engine, {67});
    const auto from_tape = engine.pitch_cache(0, SoundSlot::a).copy(67);
    REQUIRE(from_tape != nullptr);
    CHECK(std::abs(cents(peak_hz(*from_tape), 2.0 * tone * fifth)) <= 2.0);

    REQUIRE(engine.render_stretch_next(0, SoundSlot::a));
    const auto stretched = engine.playing_sound(0, SoundSlot::a);
    // A new sound: the cache starts over for it.
    CHECK(engine.pitch_cache(0, SoundSlot::a).copy(67) == nullptr);
    (void)pun::test::fill_pitch_cache(engine, {67});
    const auto key = engine.pitch_cache(0, SoundSlot::a).copy(67);
    REQUIRE(key != nullptr);
    CHECK(std::abs(key->frames() - stretched->frames()) <= stretched->frames() / 100);
    CHECK(std::abs(cents(peak_hz(*key), tone * fifth)) <= 2.0);
    CHECK(engine.pitch_cache(0, SoundSlot::a).stats().stale_keys == 0);

    // Played: the cached key of the stretched copy.
    pun::test::OfflineRenderOptions options;
    options.channels = 1;
    options.script = {{engine.sample_time(), Command::make_note_on(67, 1.0f)}};
    const auto out = pun::test::render_seconds(engine, 0.5, options);
    CHECK(std::abs(cents(peak_hz(out.channels[0]), tone * fifth)) <= 2.0);
}

TEST_CASE("stretch: loop points land on the same musical positions", "[stretch][loop]")
{
    // 2 s: a quiet tone with sharp hits at 0.5 s and 1.5 s (frames 24000
    // and 72000), the loop between them; 1/2 bar at 120 BPM is 1 s.
    std::vector<float> v = pun::test::sine_wave(110.0, rate, 96000, 0.05);
    for (const std::size_t hit : {std::size_t{24000}, std::size_t{72000}}) {
        for (std::size_t i = 0; i < 480; ++i) {
            v[hit + i] += 0.9f * static_cast<float>(std::exp(-static_cast<double>(i) / 60.0)) *
                          static_cast<float>(std::sin(2.0 * 3.141592653589793 * 1500.0 * static_cast<double>(i) / rate));
        }
    }
    const auto source = Sample::make_mono(rate, v);
    ZoneLoop loop;
    loop.on = true;
    loop.start = 24000;
    loop.end = 72000;
    loop.crossfade_ms = 0.0;

    Engine engine(manual_config());
    engine.prepare(rate, 128);
    auto snap = shaped(source, bars_shape(0.5, true));
    snap->zone.loop = loop;
    engine.publish(0, std::move(snap));
    REQUIRE(engine.render_shape_next(0, SoundSlot::a));
    const auto tape = engine.playing_sound(0, SoundSlot::a);
    const ShapeReadout tape_shape = engine.shape_status(0, SoundSlot::a).playing;
    REQUIRE(engine.render_stretch_next(0, SoundSlot::a));
    const auto stretched = engine.playing_sound(0, SoundSlot::a);
    const ShapeReadout stretched_shape = engine.shape_status(0, SoundSlot::a).playing;
    REQUIRE(stretched_shape.stretch);
    REQUIRE(stretched->frames() == tape->frames());

    // The same frames in both, at the map's positions.
    const LoopPoints a = resolve_loop(loop, *tape, tape_shape, true);
    const LoopPoints b = resolve_loop(loop, *stretched, stretched_shape, true);
    CHECK(a.start == b.start);
    CHECK(a.end == b.end);
    CHECK(b.start == 12000.0);
    CHECK(b.end == 36000.0);
    // And the hits are there in the stretched copy (within 1 ms).
    const std::int64_t first = first_above(*stretched, 6000, 0.3f);
    const std::int64_t second = first_above(*stretched, 24000, 0.3f);
    std::printf("stretch loop: hits at %lld and %lld (loop %.0f..%.0f)\n", static_cast<long long>(first),
                static_cast<long long>(second), b.start, b.end);
    CHECK(std::abs(first - 12000) <= 48);
    CHECK(std::abs(second - 36000) <= 48);
}

TEST_CASE("stretch: a newer change cancels the render in progress", "[stretch]")
{
    // 30 s of noise and tone stretched to 60 s takes a while: long enough to
    // land the second request while the first renders.
    std::vector<float> v = pun::test::sine_wave(330.0, rate, 30 * 48000, 0.3);
    std::uint32_t seed = 1;
    for (float& x : v) {
        seed = seed * 1664525u + 1013904223u;
        x += 0.1f * (static_cast<float>(seed >> 8) / 16777216.0f - 0.5f);
    }
    const auto source = Sample::make_mono(rate, v);
    std::mutex m;
    std::vector<ShapeReadout> done;
    SoundStretcher stretcher([&](const SoundStretcher::Job& job, std::shared_ptr<const Sample> rendered) {
        std::lock_guard lock(m);
        CHECK(rendered->frames() == job.shape.frames);
        done.push_back(job.shape);
    });
    const ShapeReadout slow = read_shape(*source, bars_shape(30.0, true)); // 60 s: 0.5x
    const ShapeReadout quick = read_shape(*source, bars_shape(5.0, true)); // 10 s: 3x
    REQUIRE(slow.stretch);
    REQUIRE(quick.stretch);
    stretcher.request({source, slow});
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    SoundStretcher::Stats s = stretcher.stats();
    while (!(s.rendering && s.progress > 0.0) && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        s = stretcher.stats();
    }
    REQUIRE(s.rendering);
    CHECK(s.progress > 0.0);
    CHECK(s.progress < 1.0);
    // The same job again is already on its way; another one replaces it.
    stretcher.request({source, slow});
    CHECK(stretcher.stats().cancelled == 0);
    stretcher.request({source, quick});
    REQUIRE(stretcher.wait_until_idle(std::chrono::seconds(30)));
    s = stretcher.stats();
    CHECK(s.cancelled == 1);
    CHECK(s.renders == 1);
    CHECK(s.requests == 3);
    std::lock_guard lock(m);
    REQUIRE(done.size() == 1);
    CHECK(done[0].same_render(quick));
}

TEST_CASE("stretch: in the engine a new setting cancels the stretch on its way; STRETCHING shows progress",
          "[stretch]")
{
    EngineConfig config;
    config.tracks = 2;
    Engine engine(config);
    engine.prepare(rate, 256);
    const auto source = Sample::make_mono(rate, pun::test::sine_wave(220.0, rate, 20 * 48000, 0.5));
    engine.publish(0, shaped(source, bars_shape(20.0, true))); // 20 s to 40 s
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    Engine::ShapeStatus status = engine.shape_status(0, SoundSlot::a);
    while (!(status.stretching && status.stretch_progress > 0.0) && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        status = engine.shape_status(0, SoundSlot::a);
    }
    REQUIRE(status.stretching);
    CHECK(status.stretch_progress > 0.0);
    CHECK(status.stretch_progress < 1.0);
    engine.publish(0, shaped(source, bars_shape(5.0, true))); // 10 s: the older render stops
    REQUIRE(engine.wait_for_shape(std::chrono::seconds(30)));
    status = engine.shape_status(0, SoundSlot::a);
    CHECK(status.up_to_date);
    CHECK_FALSE(status.stretching);
    CHECK(status.stretches.cancelled == 1);
    CHECK(status.stretches.renders == 1);
    const auto sound = engine.playing_sound(0, SoundSlot::a);
    REQUIRE(sound != nullptr);
    CHECK(sound->frames() == 480000);
    CHECK(std::abs(cents(peak_hz(*sound), tone)) <= 1.0);
}

TEST_CASE("stretch: an export waits for the stretched copies and renders bit for bit the same", "[stretch][export]")
{
    const SetState set = bars_set(true);
    ExportProgress p;
    const HashSink a = export_hash(set, &p);
    const HashSink b = export_hash(set);
    CHECK(a.frames == b.frames);
    CHECK(a.hash == b.hash);
    CHECK(p.prepare_done > 0);

    // What it played: the stretched copies (PREPARING rendered them), the
    // same as an engine that rendered every copy first.
    Engine engine(manual_config());
    engine.prepare(rate, 256);
    REQUIRE(engine.restore_set(set));
    while (engine.render_shape_next()) {
    }
    for (std::size_t t = 0; t < 2; ++t) {
        const Engine::ShapeStatus status = engine.shape_status(t, SoundSlot::a);
        CHECK(status.up_to_date);
        CHECK(status.playing.stretch);
    }
}

TEST_CASE("stretch: notes over the stretched copy's swap and a tempo change don't allocate or lock",
          "[stretch][realtime][rt-guard]")
{
    pun::test::ViolationLog log;
    EngineConfig config = manual_config();
    config.violation_handler = &pun::test::ViolationLog::record;
    config.violation_context = &log;
    Engine engine(config);
    engine.prepare(rate, 128);
    const auto source = Sample::make_mono(rate, pun::test::sine_wave(220.0, rate, 48000, 0.3));
    auto snap = shaped(source, bars_shape(0.25, true)); // 1 s to 0.5 s
    snap->zone.loop.on = true;
    snap->zone.loop.start = 12000;
    snap->zone.loop.end = 36000;
    engine.publish(0, std::move(snap));
    REQUIRE(engine.render_shape_next(0, SoundSlot::a));
    const double tempos[] = {120.0, 100.0, 140.0, 120.0};
    for (int round = 0; round < 4; ++round) {
        pun::test::OfflineRenderOptions options;
        options.blocks = pun::test::BlockSizes::random(1, 128, 7 + round);
        const std::int64_t t0 = engine.sample_time();
        for (std::uint8_t k = 0; k < 8; ++k) {
            options.script.push_back({t0 + k * 300, Command::make_note_on(static_cast<std::uint8_t>(56 + k), 0.5f)});
            options.script.push_back({t0 + 4000 + k * 500, Command::make_note_off(static_cast<std::uint8_t>(56 + k))});
        }
        (void)pun::test::render_offline(engine, 6000, options);
        // Between blocks, as from the worker: the copy swaps in while notes sound.
        (void)engine.render_stretch_next(0, SoundSlot::a);
        (void)pun::test::render_offline(engine, 2000, {});
        REQUIRE(engine.push_command(Command::make_set_tempo(tempos[round])));
        (void)engine.follow_tempo();
        (void)engine.render_shape_next(0, SoundSlot::a);
    }
    CHECK(log.total() == 0);
}
