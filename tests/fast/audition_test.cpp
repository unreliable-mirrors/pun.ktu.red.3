// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The audition voice (issue #105, ADR 0130, 0133): a region of a track's
// sound looped raw (its own frames, pitch and speed) on CUE when it is live,
// else on MAIN at unity; S jumps, E moves the wrap; a loop's X-Fade seam as
// the zone reads it; a 5 ms fade on stop, on a newer start and on PANIC; the
// sound held while it plays, whatever is published meanwhile.

#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/engine.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <memory>
#include <thread>
#include <vector>

using Catch::Approx;
using pun::engine::AuditionRegion;
using pun::engine::AuditionVoice;
using pun::engine::Command;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::Event;
using pun::engine::ProjectSnapshot;
using pun::engine::Sample;
using pun::engine::SoundSlot;

namespace {

constexpr double rate = 48000.0;
constexpr std::uint32_t block = 128;
constexpr std::uint32_t fade = 240; // 5 ms at 48 kHz

struct Out {
    std::vector<float> ch[4];
};

EngineConfig manual_config()
{
    EngineConfig config = pun::test::manual_pitch_cache({}, 12);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    return config;
}

// Distinct values frame by frame (left), and their negatives (right).
std::vector<float> wiggle(std::size_t frames, float scale = 0.5f)
{
    std::vector<float> v(frames);
    for (std::size_t i = 0; i < frames; ++i) {
        v[i] = scale * static_cast<float>(std::sin(0.0123 * static_cast<double>(i)) +
                                          0.25 * std::sin(0.71 * static_cast<double>(i)));
    }
    return v;
}

std::shared_ptr<const Sample> stereo_wiggle(std::size_t frames, float scale = 0.5f)
{
    std::vector<float> l = wiggle(frames, scale);
    std::vector<float> r(l.size());
    for (std::size_t i = 0; i < l.size(); ++i) {
        r[i] = -0.5f * l[i];
    }
    return Sample::make_stereo(rate, l, r);
}

std::unique_ptr<ProjectSnapshot> instrument(std::shared_ptr<const Sample> sample)
{
    return pun::test::sampler_snapshot(std::move(sample), 60, pun::test::instant_envelope());
}

void render(Engine& engine, Out& out, std::size_t blocks, std::uint32_t channels = 2)
{
    for (std::size_t b = 0; b < blocks; ++b) {
        float* outputs[4]{};
        const std::size_t at = out.ch[0].size();
        for (std::uint32_t c = 0; c < 4; ++c) {
            out.ch[c].resize(at + block, c < channels ? -2.0f : 0.0f);
            outputs[c] = out.ch[c].data() + at;
        }
        engine.render(nullptr, 0, outputs, channels, block);
        Event e{};
        while (engine.pop_event(e)) {
        }
    }
}

std::unique_ptr<Engine> prepared(std::shared_ptr<const Sample> sample, bool cue = false)
{
    auto engine = std::make_unique<Engine>(manual_config());
    if (cue) {
        engine->set_cue_output(2);
        REQUIRE(engine->set_cue_mix(0.0f)); // CUE alone
    }
    engine->prepare(rate, block);
    engine->publish(0, instrument(std::move(sample)));
    return engine;
}

// The sound's frame `f`, channel c.
float at(const Sample& s, std::uint32_t c, std::int64_t f)
{
    return s.channel(c)[f];
}

// Counts the frames of out[from, from + n) that differ from the region
// [start, end) of `s` played from `first` (looping).
std::size_t mismatches(const Out& out, std::uint32_t c0, std::size_t from, std::size_t n, const Sample& s,
                       std::int64_t start, std::int64_t end, std::int64_t first)
{
    std::size_t bad = 0;
    std::int64_t f = first;
    for (std::size_t i = 0; i < n; ++i) {
        for (std::uint32_t c = 0; c < 2; ++c) {
            if (out.ch[c0 + c][from + i] != at(s, c, f)) {
                ++bad;
            }
        }
        f = f + 1 == end ? start : f + 1;
    }
    return bad;
}

} // namespace

TEST_CASE("audition: the region loops its frames exactly, raw at the wrap, on MAIN", "[audition][engine]")
{
    const auto sound = stereo_wiggle(4800);
    const auto engine = prepared(sound);
    CHECK_FALSE(engine->audition_playing());
    REQUIRE(engine->start_audition(0, SoundSlot::a, {1000, 1500}));
    Out out;
    render(*engine, out, 20); // 2560 frames: five passes and more
    CHECK(engine->audition_playing());
    CHECK_FALSE(engine->audition_on_cue());
    CHECK(mismatches(out, 0, 0, out.ch[0].size(), *sound, 1000, 1500, 1000) == 0);
    // The wrap is raw: frame 499 -> 500 is E - 1 -> S.
    CHECK(out.ch[0][499] == at(*sound, 0, 1499));
    CHECK(out.ch[0][500] == at(*sound, 0, 1000));
}

TEST_CASE("audition: the voice plays a sound at its own rate", "[audition]")
{
    // A 24 kHz sound in a 48 kHz engine reads half a frame per frame.
    const std::vector<float> ramp = wiggle(1000);
    const auto sound = Sample::make_mono(24000.0, ramp);
    AuditionVoice v;
    v.prepare(rate);
    v.start(*sound, {100, 600});
    const pun::engine::SincTable table;
    const pun::engine::SincResampler resampler(table);
    std::vector<float> l(400, 0.0f);
    std::vector<float> r(400, 0.0f);
    v.render_add(resampler, l.data(), r.data(), 400);
    CHECK(v.position() == Approx(300.0));
    CHECK(l[0] == ramp[100]);
    CHECK(l[2] == ramp[101]); // whole frames land exactly
    CHECK(l[200] == ramp[200]);
    CHECK(r[200] == l[200]); // mono: both sides
}

TEST_CASE("audition: moving S jumps the read to the new S", "[audition][engine]")
{
    const auto sound = stereo_wiggle(4800);
    const auto engine = prepared(sound);
    REQUIRE(engine->start_audition(0, SoundSlot::a, {1000, 2000}));
    Out out;
    render(*engine, out, 2); // 256 frames: at 1256
    REQUIRE(engine->move_audition(1100, 2000));
    render(*engine, out, 10);
    CHECK(mismatches(out, 0, 0, 256, *sound, 1000, 2000, 1000) == 0);
    CHECK(mismatches(out, 0, 256, out.ch[0].size() - 256, *sound, 1100, 2000, 1100) == 0);
}

TEST_CASE("audition: moving E moves the wrap; a read past the new E wraps at once", "[audition][engine]")
{
    const auto sound = stereo_wiggle(4800);
    SECTION("before the read: it plays on to the new E")
    {
        const auto engine = prepared(sound);
        REQUIRE(engine->start_audition(0, SoundSlot::a, {1000, 2000}));
        Out out;
        render(*engine, out, 1); // at 1128
        REQUIRE(engine->move_audition(1000, 1300));
        render(*engine, out, 8);
        CHECK(mismatches(out, 0, 0, 128, *sound, 1000, 2000, 1000) == 0);
        CHECK(mismatches(out, 0, 128, out.ch[0].size() - 128, *sound, 1000, 1300, 1128) == 0);
    }
    SECTION("past the read: it wraps at once")
    {
        const auto engine = prepared(sound);
        REQUIRE(engine->start_audition(0, SoundSlot::a, {1000, 2000}));
        Out out;
        render(*engine, out, 4); // at 1512
        REQUIRE(engine->move_audition(1000, 1300));
        render(*engine, out, 8);
        CHECK(mismatches(out, 0, 0, 512, *sound, 1000, 2000, 1000) == 0);
        CHECK(mismatches(out, 0, 512, out.ch[0].size() - 512, *sound, 1000, 1300, 1000) == 0);
    }
    SECTION("longer: the read goes on into the new frames")
    {
        const auto engine = prepared(sound);
        REQUIRE(engine->start_audition(0, SoundSlot::a, {1000, 1200}));
        Out out;
        render(*engine, out, 1); // at 1128
        REQUIRE(engine->move_audition(1000, 1600));
        render(*engine, out, 8);
        CHECK(mismatches(out, 0, 128, out.ch[0].size() - 128, *sound, 1000, 1600, 1128) == 0);
    }
}

TEST_CASE("audition: with an X-Fade the seam is the zone loop's", "[audition][engine]")
{
    // The zone: no source, its loop 1000..2000 with a 10 ms X-Fade; a note at
    // the root reaches the loop's start at frame 1000 and wraps there on.
    const auto sound = stereo_wiggle(4800);
    auto snapshot = instrument(sound);
    snapshot->zone.loop.on = true;
    snapshot->zone.loop.start = 1000;
    snapshot->zone.loop.end = 2000;
    snapshot->zone.loop.crossfade_ms = 10.0;
    Engine zone(manual_config());
    zone.set_master_limit_on(false); // exact levels
    zone.prepare(rate, block);
    zone.publish(0, std::move(snapshot));
    REQUIRE(zone.push_command(Command::make_note_on(60, 1.0f, 0, 0)));
    Out note;
    render(zone, note, 40); // 5120 frames: 4 wraps

    const auto engine = prepared(sound);
    const double x = 10.0 * 0.001 * sound->sample_rate(); // ZoneLoop::crossfade_ms in frames
    REQUIRE(engine->start_audition(0, SoundSlot::a, {1000, 2000, x}));
    Out out;
    render(*engine, out, 32); // 4096 frames
    float worst = 0.0f;
    for (std::size_t i = 0; i < out.ch[0].size(); ++i) {
        for (std::uint32_t c = 0; c < 2; ++c) {
            worst = std::max(worst, std::fabs(out.ch[c][i] - note.ch[c][1000 + i]));
        }
    }
    CHECK(worst <= 1e-6f);
    // And it is a crossfade: the frame before the wrap is not E - 1 raw.
    CHECK(out.ch[0][999] != at(*sound, 0, 1999));
    // Without the X-Fade, the raw frame.
    const auto raw = prepared(sound);
    REQUIRE(raw->start_audition(0, SoundSlot::a, {1000, 2000}));
    Out r;
    render(*raw, r, 8);
    CHECK(r.ch[0][999] == at(*sound, 0, 1999));
}

TEST_CASE("audition: on CUE when CUE is live, at the CUE level; else on MAIN at unity", "[audition][engine][cue]")
{
    const auto sound = stereo_wiggle(4800);
    SECTION("CUE live: the cue pair only")
    {
        const auto engine = prepared(sound, true);
        REQUIRE(engine->start_audition(0, SoundSlot::a, {1000, 1500}));
        Out out;
        render(*engine, out, 8, 4);
        CHECK(engine->cue_live());
        CHECK(engine->audition_playing());
        CHECK(engine->audition_on_cue());
        CHECK(mismatches(out, 2, 0, out.ch[0].size(), *sound, 1000, 1500, 1000) == 0);
        for (std::size_t i = 0; i < out.ch[0].size(); ++i) {
            REQUIRE(out.ch[0][i] == 0.0f);
            REQUIRE(out.ch[1][i] == 0.0f);
        }
    }
    SECTION("before CUE MIX's blend and at the CUE level")
    {
        const auto engine = prepared(sound, true);
        REQUIRE(engine->set_cue_mix(0.5f));
        REQUIRE(engine->set_cue_level_db(-6.0f));
        Out settle;
        render(*engine, settle, 20, 4); // the CUE level's ramp
        REQUIRE(engine->start_audition(0, SoundSlot::a, {1000, 1500}));
        Out out;
        render(*engine, out, 4, 4);
        const float g = 0.5f * pun::engine::level_gain(-6.0f); // the CUE share of the blend, x the level
        for (std::size_t i = 0; i < out.ch[2].size(); ++i) {
            REQUIRE(out.ch[2][i] == Approx(at(*sound, 0, 1000 + static_cast<std::int64_t>(i) % 500) * g).margin(1e-6));
        }
    }
    SECTION("no pair (2 outputs): MAIN at unity, past a master fader at 0 dB")
    {
        const auto engine = prepared(sound, true);
        REQUIRE(engine->start_audition(0, SoundSlot::a, {1000, 1500}));
        Out out;
        render(*engine, out, 4, 2);
        CHECK_FALSE(engine->cue_live());
        CHECK(engine->audition_playing());
        CHECK_FALSE(engine->audition_on_cue());
        CHECK(mismatches(out, 0, 0, out.ch[0].size(), *sound, 1000, 1500, 1000) == 0);
    }
    SECTION("the track's own note plays on beside it")
    {
        const auto engine = prepared(pun::test::dc_sample(0.25f, 96000), true);
        REQUIRE(engine->set_cue_mix(0.0f));
        REQUIRE(engine->push_command(Command::make_note_on(60, 1.0f, 0, 0)));
        Out settle;
        render(*engine, settle, 4, 4);
        REQUIRE(engine->start_audition(0, SoundSlot::a, {1000, 1500}));
        Out out;
        render(*engine, out, 4, 4);
        CHECK(out.ch[0].back() == Approx(0.25f).margin(1e-6)); // MAIN: the note
        CHECK(out.ch[2].back() == 0.25f);                       // CUE: the DC sound's region
    }
}

TEST_CASE("audition: stop fades out over 5 ms, then silence", "[audition][engine]")
{
    const auto sound = Sample::make_mono(rate, std::vector<float>(4800, 0.5f));
    const auto engine = prepared(sound);
    REQUIRE(engine->start_audition(0, SoundSlot::a, {0, 4800}));
    Out out;
    render(*engine, out, 2);
    REQUIRE(engine->stop_audition());
    render(*engine, out, 4);
    CHECK_FALSE(engine->audition_playing());
    CHECK(out.ch[0][255] == 0.5f);
    for (std::uint32_t k = 0; k < fade; ++k) {
        REQUIRE(out.ch[0][256 + k] == Approx(0.5f * static_cast<float>(fade - k) / fade).margin(1e-6));
    }
    for (std::size_t i = 256 + fade; i < out.ch[0].size(); ++i) {
        REQUIRE(out.ch[0][i] == 0.0f);
    }
    // A move after the stop does nothing.
    REQUIRE(engine->move_audition(100, 200));
    Out after;
    render(*engine, after, 2);
    CHECK(after.ch[0].back() == 0.0f);
}

TEST_CASE("audition: a newer start replaces it, the old one fading out over 5 ms", "[audition][engine]")
{
    // Track 0: DC 0.5; track 1: DC 0.25 on B. The old fades, the new plays at once.
    auto engine = std::make_unique<Engine>(manual_config());
    engine->prepare(rate, block);
    engine->publish(0, instrument(Sample::make_mono(rate, std::vector<float>(4800, 0.5f))));
    auto second = instrument(Sample::make_mono(rate, std::vector<float>(4800, 0.1f)));
    second->zone.b.sample = Sample::make_mono(rate, std::vector<float>(4800, 0.25f));
    engine->publish(1, std::move(second));
    REQUIRE(engine->start_audition(0, SoundSlot::a, {0, 4800}));
    Out out;
    render(*engine, out, 2);
    REQUIRE(engine->start_audition(1, SoundSlot::b, {0, 4800}));
    render(*engine, out, 4);
    CHECK(engine->audition_playing());
    for (std::uint32_t k = 0; k < fade; ++k) {
        REQUIRE(out.ch[0][256 + k] == Approx(0.25f + 0.5f * static_cast<float>(fade - k) / fade).margin(1e-6));
    }
    for (std::size_t i = 256 + fade; i < out.ch[0].size(); ++i) {
        REQUIRE(out.ch[0][i] == 0.25f);
    }
    // A start on a sound the track does not have stops it.
    REQUIRE(engine->start_audition(0, SoundSlot::b, {0, 4800}));
    render(*engine, out, 4);
    CHECK_FALSE(engine->audition_playing());
    CHECK(out.ch[0].back() == 0.0f);
    CHECK_FALSE(engine->start_audition(engine->track_count(), SoundSlot::a, {0, 100}));
}

TEST_CASE("audition: it plays the source frames, not the shaped sound", "[audition][engine]")
{
    const auto source = stereo_wiggle(48000);
    Engine engine(manual_config());
    engine.prepare(rate, block);
    auto s = pun::test::sampler_snapshot(nullptr, 60, pun::test::instant_envelope());
    s->zone.source = source;
    s->zone.shape.start = 24000; // the played sound starts at source frame 24000
    s->zone.shape.speed = 1.5;
    engine.publish(0, std::move(s));
    REQUIRE(engine.render_shape_next());
    REQUIRE(engine.start_audition(0, SoundSlot::a, {100, 700}));
    Out out;
    render(engine, out, 8);
    CHECK(engine.audition_playing());
    CHECK(mismatches(out, 0, 0, out.ch[0].size(), *source, 100, 700, 100) == 0);
}

TEST_CASE("audition: PANIC stops it with the fade", "[audition][engine][panic]")
{
    const auto sound = Sample::make_mono(rate, std::vector<float>(4800, 0.5f));
    const auto engine = prepared(sound);
    REQUIRE(engine->start_audition(0, SoundSlot::a, {0, 4800}));
    Out out;
    render(*engine, out, 2);
    REQUIRE(engine->panic());
    render(*engine, out, 4);
    CHECK_FALSE(engine->audition_playing());
    CHECK(out.ch[0][256] == 0.5f);
    CHECK(out.ch[0][256 + fade / 2] == Approx(0.25f).margin(1e-6));
    CHECK(out.ch[0][256 + fade] == 0.0f);
    CHECK(out.ch[0].back() == 0.0f);
    SECTION("PANIC HOLD too")
    {
        REQUIRE(engine->start_audition(0, SoundSlot::a, {0, 4800}));
        render(*engine, out, 2);
        REQUIRE(engine->panic(true));
        render(*engine, out, 4);
        CHECK_FALSE(engine->audition_playing());
        CHECK(out.ch[0].back() == 0.0f);
    }
}

TEST_CASE("audition: export cuts it and starts none", "[audition][engine]")
{
    const auto sound = Sample::make_mono(rate, std::vector<float>(4800, 0.5f));
    const auto engine = prepared(sound);
    REQUIRE(engine->start_audition(0, SoundSlot::a, {0, 4800}));
    Out out;
    render(*engine, out, 1);
    engine->set_export(true);
    REQUIRE(engine->start_audition(0, SoundSlot::a, {0, 4800}));
    render(*engine, out, 2);
    CHECK_FALSE(engine->audition_playing());
    CHECK(out.ch[0][128] == 0.0f);
    CHECK(out.ch[0].back() == 0.0f);
}

TEST_CASE("audition: a sound replaced mid-audition plays on and is freed once it lets go",
          "[audition][engine]")
{
    auto engine = std::make_unique<Engine>(manual_config());
    engine->prepare(rate, block);
    auto first = stereo_wiggle(4800);
    const std::weak_ptr<const Sample> weak = first;
    engine->publish(0, instrument(first));
    REQUIRE(engine->start_audition(0, SoundSlot::a, {1000, 1500}));
    Out out;
    render(*engine, out, 2);
    // The track's sound is replaced; nothing else holds the old one.
    const auto second = stereo_wiggle(4800, 0.25f);
    engine->publish(0, instrument(second));
    const std::vector<float> old_left(first->channel(0) + 1000, first->channel(0) + 1500);
    first.reset();
    render(*engine, out, 16);
    CHECK_FALSE(weak.expired());
    std::size_t bad = 0;
    for (std::size_t i = 0; i < out.ch[0].size(); ++i) {
        bad += out.ch[0][i] != old_left[i % 500] ? 1 : 0;
    }
    CHECK(bad == 0);
    CHECK(engine->playing_sound(0, SoundSlot::a) == second);

    // Stopped: the old snapshot is let go and housekeeping frees the sound.
    REQUIRE(engine->stop_audition());
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!weak.expired() && std::chrono::steady_clock::now() < deadline) {
        render(*engine, out, 1);
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    CHECK(weak.expired());

    // A new start takes the new sound.
    REQUIRE(engine->start_audition(0, SoundSlot::a, {1000, 1500}));
    Out next;
    render(*engine, next, 4);
    CHECK(mismatches(next, 0, 0, next.ch[0].size(), *second, 1000, 1500, 1000) == 0);
}

TEST_CASE("audition: start, move, stop, PANIC and replaced sounds on the audio thread: no allocation or lock",
          "[audition][engine][realtime][rt-guard]")
{
    if constexpr (pun::engine::audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        EngineConfig config = manual_config();
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        engine.set_cue_output(2);
        engine.prepare(rate, 512);
        Out out;
        for (int round = 0; round < 24; ++round) {
            if (round % 6 == 0) {
                auto s = instrument(stereo_wiggle(4800, 0.1f * static_cast<float>(1 + round % 4)));
                s->zone.b.sample = stereo_wiggle(2400);
                engine.publish(0, std::move(s));
            }
            const auto r = static_cast<std::int64_t>(round);
            switch (round % 5) {
            case 0:
                REQUIRE(engine.start_audition(0, round % 2 == 0 ? SoundSlot::a : SoundSlot::b,
                                              {100 + r, 1500 + 10 * r, round % 3 == 0 ? 96.0 : 0.0}));
                break;
            case 1:
                REQUIRE(engine.move_audition(200 + r, 1400 - r));
                break;
            case 2:
                REQUIRE(engine.move_audition(200 + r, 900));
                break;
            case 3:
                REQUIRE((round % 2 == 0 ? engine.stop_audition() : engine.panic()));
                break;
            default:
                REQUIRE(engine.start_audition(1, SoundSlot::a, {0, 1000})); // no sound on track 1
                break;
            }
            engine.set_export(round == 22);
            for (int b = 0; b < 3; ++b) {
                float* outputs[4]{};
                std::vector<float> buffers[4];
                for (std::uint32_t c = 0; c < 4; ++c) {
                    buffers[c].assign(512, 0.0f);
                    outputs[c] = buffers[c].data();
                }
                engine.render(nullptr, 0, outputs, round % 4 == 0 ? 2u : 4u, 512);
                Event e{};
                while (engine.pop_event(e)) {
                }
            }
        }
        CHECK(log.total() == 0);
    }
}
