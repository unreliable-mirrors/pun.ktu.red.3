// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// CHANNELS (issue #294, ADR 0337): a stereo sound plays STEREO, L (the left
// channel on both sides), R, or MONO ((L + R) / 2 on both), chosen in its
// shape; the voices pick what they read, on every read path: the root, a
// cached copy, a live shifter, a varispeed render, a stretched copy, GLIDE's
// move onto a shifter and its landing, and the audition. Checked against a
// mono sample of what should be heard (the left side, the right, or their
// average) played the same way: both sides equal and the same level (the
// same audio where nothing but the read differs). Pan on an L sound works
// as on a mono sound. A stereo SOUND IN take with one side silent (below
// -60 dBFS) plays the other side on both and says so; both silent or both
// with signal stay STEREO; a master take is not checked. And none of it
// allocates or locks on the audio thread.

#include "support/offline_render.hpp"
#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/midi_fx.hpp>
#include <pun/engine/pitch_cache.hpp>
#include <pun/engine/sound_shape.hpp>
#include <pun/engine/take.hpp>
#include <pun/engine/voice_pool.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <memory>
#include <span>
#include <vector>

using namespace pun::engine;

namespace {

constexpr double rate = 48000.0;
constexpr std::uint8_t root_note = 60;
constexpr std::uint8_t up = 67; // a fifth up: a copy or a live shifter

EngineConfig manual_config()
{
    EngineConfig config = pun::test::manual_pitch_cache({}, 0);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    return config;
}

// The two sides: different pitches and levels, so a side's level tells it apart.
std::vector<float> left_side(std::size_t frames) { return pun::test::sine_wave(220.0, rate, frames, 0.5); }
std::vector<float> right_side(std::size_t frames) { return pun::test::sine_wave(330.0, rate, frames, 0.1, 1.0); }

std::shared_ptr<const Sample> stereo_sound(double seconds = 2.0)
{
    const auto n = static_cast<std::size_t>(seconds * rate);
    return Sample::make_stereo(rate, left_side(n), right_side(n));
}

// What a CHANNELS setting should sound like, as a mono sample.
std::shared_ptr<const Sample> expected_mono(SoundChannels channels, double seconds = 2.0)
{
    const auto n = static_cast<std::size_t>(seconds * rate);
    const std::vector<float> l = left_side(n);
    const std::vector<float> r = right_side(n);
    std::vector<float> m(n);
    for (std::size_t i = 0; i < n; ++i) {
        m[i] = channels == SoundChannels::left    ? l[i]
               : channels == SoundChannels::right ? r[i]
                                                  : 0.5f * (l[i] + r[i]);
    }
    return Sample::make_mono(rate, m);
}

enum class Path { root, cached, live, varispeed, stretched, glide, audition };

const char* path_name(Path p)
{
    switch (p) {
    case Path::root: return "root";
    case Path::cached: return "cached";
    case Path::live: return "live";
    case Path::varispeed: return "varispeed";
    case Path::stretched: return "stretched";
    case Path::glide: return "glide";
    case Path::audition: return "audition";
    }
    return "?";
}

struct Played {
    std::vector<float> l;
    std::vector<float> r;
    std::vector<KeySource> sources; // the held voice's source at each block
};

// Plays `sound` with `channels` along `path` on track 0 for 0.6 s (pan
// `pan`); the sources it played from.
Played play(const std::shared_ptr<const Sample>& sound, SoundChannels channels, Path path, float pan = 0.0f,
            ViolationHandler handler = nullptr, void* context = nullptr)
{
    EngineConfig config = manual_config();
    config.violation_handler = handler;
    config.violation_context = context;
    Engine engine(config);
    engine.set_master_limit_on(false);
    engine.prepare(rate, 128);
    auto snapshot = pun::test::sampler_snapshot(sound, root_note, pun::test::instant_envelope());
    snapshot->zone.shape.channels = channels;
    if (path == Path::varispeed || path == Path::stretched) {
        snapshot->zone.source = sound;
        snapshot->zone.sample = nullptr;
        SoundShape& shape = snapshot->zone.shape;
        if (path == Path::varispeed) {
            shape.mode = TimeMode::speed;
            shape.speed = 1.5;
        } else { // 4 s is 2 bars at 120: 1 bar stretches it
            shape.mode = TimeMode::bars;
            shape.bars = 1.0;
            shape.tempo_bpm = 120.0;
            shape.keep_pitch = true;
        }
    }
    engine.publish(0, std::move(snapshot));
    if (path == Path::varispeed || path == Path::stretched) {
        REQUIRE(engine.render_shape_next(0, SoundSlot::a));
        if (path == Path::stretched) {
            REQUIRE(engine.render_stretch_next(0, SoundSlot::a));
            REQUIRE(engine.shape_status(0, SoundSlot::a).playing.stretch);
        }
    }
    REQUIRE(engine.set_track_pan(0, pan));
    if (path == Path::cached || path == Path::glide) {
        (void)pun::test::fill_pitch_cache(engine, {up});
    }
    if (path == Path::glide) {
        REQUIRE(engine.set_track_midi_fx(0, 0, MidiFxType::glide));
        REQUIRE(engine.set_track_midi_fx_param(0, 0, GlideMidiEffect::time, 50.0f));
    }
    pun::test::OfflineRenderOptions warm;
    (void)pun::test::render_offline(engine, 256, warm); // the copies and settings are picked up

    const std::int64_t t0 = engine.sample_time();
    if (path == Path::audition) {
        AuditionRegion region;
        region.start = 0;
        region.end = 48000;
        REQUIRE(engine.start_audition(0, SoundSlot::a, region));
    }
    pun::test::OfflineRenderOptions options;
    if (path != Path::audition) {
        const std::uint8_t first = path == Path::cached || path == Path::live ? up : root_note;
        options.script.push_back({t0, Command::make_note_on(first, 1.0f)});
        if (path == Path::glide) { // legato up after 0.1 s: slides 50 ms, lands on the copy
            options.script.push_back({t0 + 4800, Command::make_note_on(up, 1.0f)});
        }
    }
    Played out;
    const std::int64_t total = 28800; // 0.6 s
    for (std::int64_t done = 0; done < total; done += 128) {
        pun::test::OfflineRenderOptions block = options;
        block.script.clear();
        for (const auto& s : options.script) {
            if (s.time >= t0 + done && s.time < t0 + done + 128) {
                block.script.push_back(s);
            }
        }
        const pun::test::AudioBuffer b = pun::test::render_offline(engine, 128, block);
        out.l.insert(out.l.end(), b.channels[0].begin(), b.channels[0].end());
        out.r.insert(out.r.end(), b.channels[1].begin(), b.channels[1].end());
        const VoiceInfo v = engine.voices().info(0);
        out.sources.push_back(v.source);
        if (v.stage != AmpEnvelope::Stage::idle && v.source != KeySource::osc) {
            CHECK(v.channels == channels);
        }
    }
    return out;
}

// The steady part heard: from 0.2 s (after a live shifter's latency, and
// GLIDE's slide and landing) to 0.55 s.
std::span<const float> steady(const std::vector<float>& x) { return std::span<const float>(x).subspan(9600, 16800); }

double rms(std::span<const float> x)
{
    double s = 0.0;
    for (const float v : x) {
        s += static_cast<double>(v) * v;
    }
    return std::sqrt(s / static_cast<double>(x.size()));
}

double db(double ratio) { return 20.0 * std::log10(ratio); }

float max_diff(std::span<const float> a, std::span<const float> b)
{
    float d = 0.0f;
    for (std::size_t i = 0; i < a.size(); ++i) {
        d = std::max(d, std::abs(a[i] - b[i]));
    }
    return d;
}

bool has(const Played& p, KeySource s) { return std::ranges::find(p.sources, s) != p.sources.end(); }

} // namespace

TEST_CASE("CHANNELS: a stereo sample plays L, R or MONO on both sides, on every read path", "[channels][sampler]")
{
    const Path path =
        GENERATE(Path::root, Path::cached, Path::live, Path::varispeed, Path::stretched, Path::glide, Path::audition);
    const SoundChannels channels = GENERATE(SoundChannels::left, SoundChannels::right, SoundChannels::mono);
    CAPTURE(path_name(path), sound_channels_name(channels));
    const double seconds = path == Path::stretched ? 4.0 : 2.0;
    const Played got = play(stereo_sound(seconds), channels, path);
    const Played want = play(expected_mono(channels, seconds), SoundChannels::stereo, path);

    // Both sides are the same signal, exactly.
    CHECK(max_diff(got.l, got.r) == 0.0f);
    // At the level of what should be heard (the other side not in it).
    const double level = rms(steady(got.l));
    const double expected = rms(steady(want.l));
    std::printf("CHANNELS %-6s %-9s: %.4f vs %.4f (%+.3f dB)\n", sound_channels_name(channels), path_name(path), level,
                expected, db(level / expected));
    REQUIRE(expected > 0.01);
    CHECK(std::abs(db(level / expected)) < 0.25);
    // Where only the read differs (no shifter or stretcher in between), the same audio.
    if (path == Path::root || path == Path::varispeed || path == Path::audition) {
        CHECK(max_diff(got.l, want.l) < 1e-5f);
    }
    // The path taken.
    switch (path) {
    case Path::cached: CHECK(has(got, KeySource::cached)); break;
    case Path::live: CHECK(has(got, KeySource::live)); break;
    case Path::glide: // onto a shifter for the slide, then landed on the copy
        CHECK(has(got, KeySource::live));
        CHECK(got.sources.back() == KeySource::cached);
        break;
    default: break;
    }
}

TEST_CASE("CHANNELS: STEREO plays the two sides as before; a mono sample ignores CHANNELS", "[channels][sampler]")
{
    const Path path = GENERATE(Path::root, Path::cached, Path::live);
    CAPTURE(path_name(path));
    const Played stereo = play(stereo_sound(), SoundChannels::stereo, path);
    // The sides differ, each at its own level.
    CHECK(rms(steady(stereo.l)) > 3.0 * rms(steady(stereo.r)));
    // A mono sample set to R plays as it does at STEREO, bit for bit.
    const auto mono = expected_mono(SoundChannels::left);
    const Played as_r = play(mono, SoundChannels::right, path);
    const Played as_is = play(mono, SoundChannels::stereo, path);
    CHECK(max_diff(as_r.l, as_is.l) == 0.0f);
    CHECK(max_diff(as_r.r, as_is.r) == 0.0f);
}

TEST_CASE("CHANNELS: Pan on an L sound works as on a mono sound", "[channels][sampler][pan]")
{
    const float pan = GENERATE(-1.0f, -0.4f, 0.5f, 1.0f);
    CAPTURE(pan);
    const Played l = play(stereo_sound(), SoundChannels::left, Path::root, pan);
    const Played mono = play(expected_mono(SoundChannels::left), SoundChannels::stereo, Path::root, pan);
    CHECK(max_diff(l.l, mono.l) == 0.0f);
    CHECK(max_diff(l.r, mono.r) == 0.0f);
    // Panned, the sides differ (a balance of one signal).
    CHECK(max_diff(l.l, l.r) > 0.01f);
}

TEST_CASE("CHANNELS: the voices read it at the note on; a note playing keeps what it took", "[channels][sampler]")
{
    VoicePool pool(4, 2, 2);
    pool.prepare(rate);
    SamplerZone zone;
    zone.sample = stereo_sound();
    zone.root_key = root_note;
    zone.amp = pun::test::instant_envelope();
    zone.shape.channels = SoundChannels::right;
    REQUIRE(pool.note_on(zone, nullptr, nullptr, root_note, 1.0f, 0) == KeySource::root);
    CHECK(pool.info(0).channels == SoundChannels::right);
    zone.shape.channels = SoundChannels::stereo;
    std::vector<float> l(64, 0.0f);
    std::vector<float> r(64, 0.0f);
    pool.render(l.data(), r.data(), 64, 0);
    CHECK(max_diff(l, r) == 0.0f); // still R on both sides
    REQUIRE(pool.note_on(zone, nullptr, nullptr, 62, 1.0f, 64) == KeySource::live);
    CHECK(pool.info(1).channels == SoundChannels::stereo);
    // B has its own.
    zone.b.sample = stereo_sound();
    zone.b.root_key = root_note;
    zone.b.shape.channels = SoundChannels::mono;
    pool.reset();
    REQUIRE(pool.note_on(zone, nullptr, nullptr, root_note, 1.0f, 0) == KeySource::root);
    CHECK(pool.info(0, SoundSlot::a).channels == SoundChannels::stereo);
    CHECK(pool.info(0, SoundSlot::b).channels == SoundChannels::mono);
    CHECK(std::string(sound_channels_name(SoundChannels::left)) == "L");
    CHECK(std::string(sound_channels_name(SoundChannels::mono)) == "MONO");
}

namespace {

// Two input channels: `left` and `right` (frame -> value), STOP INTO the
// track's take at a bar line, copied; the take events.
struct TakeRun {
    TakeInfo info;
    std::vector<Event> events;
    SoundChannels zone_channels = SoundChannels::stereo;
};

TakeRun take(std::function<float(std::int64_t)> left, std::function<float(std::int64_t)> right,
             TrackSource source = TrackSource::stereo(0), float silence = 0.001f)
{
    EngineConfig config = manual_config();
    config.take_silence_threshold = silence;
    Engine engine(config);
    engine.set_master_limit_on(false);
    engine.prepare(rate, 512);
    REQUIRE(engine.set_track_source(0, source));
    if (source.kind == SourceKind::master) { // the master hears track 1's input
        REQUIRE(engine.set_track_source(1, TrackSource::stereo(0)));
        REQUIRE(engine.set_track_monitor(1, true));
    }
    REQUIRE(engine.set_take_length(0, 1).fits);
    TakeRun run;
    std::vector<float> in[2] = {std::vector<float>(512), std::vector<float>(512)};
    std::vector<float> l(512);
    std::vector<float> r(512);
    const std::int64_t stop = 96000 + 1000; // in bar 2 (120 BPM): keeps bar 1 at the line of bar 3
    bool pushed = false;
    for (std::int64_t now = 0; now < 3 * 96000 + 4096; now += 512) {
        for (std::uint32_t i = 0; i < 512; ++i) {
            in[0][i] = left(now + i);
            in[1][i] = right(now + i);
        }
        if (!pushed && now + 512 > stop) {
            REQUIRE(engine.push_command(Command::make_stop_take(0, 1)));
            pushed = true;
        }
        const float* inputs[] = {in[0].data(), in[1].data()};
        float* outputs[] = {l.data(), r.data()};
        engine.render(inputs, 2, outputs, 2, 512);
        (void)engine.copy_takes();
        Event e{};
        while (engine.pop_event(e)) {
            if (e.type == EventType::take) {
                run.events.push_back(e);
            }
        }
    }
    run.info = engine.last_take(0);
    if (const auto zone = engine.track_zone(0); zone.has_value()) {
        run.zone_channels = zone->shape.channels;
    }
    return run;
}

float tone(std::int64_t f)
{
    return 0.3f * static_cast<float>(std::sin(2.0 * 3.141592653589793 * 220.0 * static_cast<double>(f) / rate));
}
float quiet(std::int64_t f) { return 0.0009f * static_cast<float>(std::sin(0.01 * static_cast<double>(f))); } // -61 dBFS
float hush(std::int64_t f) { return 0.0005f * static_cast<float>(std::sin(0.013 * static_cast<double>(f))); } // -66 dBFS

} // namespace

TEST_CASE("CHANNELS: a stereo SOUND IN take with one side silent plays the other on both, and says so",
          "[channels][take][engine]")
{
    const bool silent_right = GENERATE(true, false);
    CAPTURE(silent_right);
    const TakeRun run = silent_right ? take(tone, quiet) : take(quiet, tone);
    REQUIRE(run.info.result == TakeResult::kept);
    REQUIRE(run.info.sound != nullptr);
    CHECK(run.info.sound->channel_count() == 2); // the file is never changed
    const SoundChannels side = silent_right ? SoundChannels::left : SoundChannels::right;
    CHECK(run.info.channels == side);
    CHECK(run.info.one_side_silent());
    CHECK(run.info.shape.channels == side);
    CHECK(run.zone_channels == side); // the track's sound plays it
    const float silent = silent_right ? run.info.peak_right : run.info.peak_left;
    const float heard = silent_right ? run.info.peak_left : run.info.peak_right;
    CHECK(silent < take_silent_side_peak);
    CHECK(silent > 0.0005f); // -61 dBFS: quiet, not zero
    CHECK(heard == run.info.peak);
    REQUIRE(run.events.size() == 1);
    CHECK(run.events[0].payload.take.result == TakeResult::kept);
    CHECK(run.events[0].payload.take.channels == static_cast<std::uint8_t>(side));
}

TEST_CASE("CHANNELS: both sides with signal, both silent, a master take and a mono take stay STEREO",
          "[channels][take][engine]")
{
    SECTION("both with signal")
    {
        const TakeRun run = take(tone, [](std::int64_t f) { return 0.5f * tone(f + 37); });
        REQUIRE(run.info.result == TakeResult::kept);
        CHECK(run.info.channels == SoundChannels::stereo);
        CHECK_FALSE(run.info.one_side_silent());
        CHECK(run.zone_channels == SoundChannels::stereo);
        REQUIRE(run.events.size() == 1);
        CHECK(run.events[0].payload.take.channels == 0);
    }
    SECTION("both below -60 dBFS (kept: the take's silence threshold set lower)")
    {
        const TakeRun run = take(hush, quiet, TrackSource::stereo(0), 0.0001f);
        REQUIRE(run.info.result == TakeResult::kept);
        CHECK(run.info.channels == SoundChannels::stereo);
        CHECK(run.zone_channels == SoundChannels::stereo);
    }
    SECTION("a master take is not checked")
    {
        const TakeRun run = take(tone, [](std::int64_t) { return 0.0f; }, TrackSource::master());
        REQUIRE(run.info.result == TakeResult::kept);
        CHECK(run.info.channels == SoundChannels::stereo);
    }
    SECTION("a mono take")
    {
        const TakeRun run = take(tone, [](std::int64_t) { return 0.0f; }, TrackSource::mono(0));
        REQUIRE(run.info.result == TakeResult::kept);
        CHECK(run.info.sound->channel_count() == 1);
        CHECK(run.info.channels == SoundChannels::stereo);
    }
    // The rule itself.
    CHECK(take_channels(0.5f, 0.0009f) == SoundChannels::left);
    CHECK(take_channels(0.0f, 0.001f) == SoundChannels::right);
    CHECK(take_channels(0.0009f, 0.0009f) == SoundChannels::stereo);
    CHECK(take_channels(0.2f, 0.3f) == SoundChannels::stereo);
}

TEST_CASE("CHANNELS: L, R and MONO on every path don't allocate or lock on the audio thread",
          "[channels][realtime][rt-guard]")
{
    if constexpr (audio_thread_guard_enabled) {
        for (const Path path : {Path::root, Path::cached, Path::live, Path::glide, Path::audition}) {
            for (const SoundChannels ch : {SoundChannels::left, SoundChannels::right, SoundChannels::mono}) {
                CAPTURE(path_name(path), sound_channels_name(ch));
                pun::test::ViolationLog log;
                (void)play(stereo_sound(), ch, path, 0.3f, &pun::test::ViolationLog::record, &log);
                CHECK(log.total() == 0);
            }
        }
    } else {
        SUCCEED("guard compiled out in release builds");
    }
}
