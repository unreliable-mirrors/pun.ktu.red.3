// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// GLIDE lands clean (issue #293, ADR 0334): a sample voice slides on a live
// pitch shifter, and when the slide lands it crossfades (10 ms, equal power)
// from the shifter to the plain playback a key press of its note gives (the
// root, or its cached copy), at the position heard, and frees the shifter.
// Checked against a plain voice of the landed note started with it, so at
// the same position: once the crossfade is done they are the same output.
// G2 -> B2 -> back to G2, from the root and from cached keys (mono, and a
// looped stereo sound); a new slide during the crossfade goes back to the
// shifter and lands on its own note; a key with no copy yet stays on the
// shifter (its copy is asked for) and lands clean the next time; a VARISPEED
// keymap zone (no shifter) ends on its note's rate; and it all runs under
// the audio-thread guard.
//
// The tolerance (1e-6, about -120 dB of full scale): once landed, the glided
// voice reads the same copy through the same resampler at the same position
// (rate 1: whole frames) with the same envelope as the reference, so the two
// differ only by float rounding, if at all.

#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/keymap.hpp>
#include <pun/engine/midi_fx.hpp>
#include <pun/engine/pitch_cache.hpp>
#include <pun/engine/voice_pool.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <numbers>
#include <vector>

using Catch::Approx;
using namespace pun::engine;

namespace {

constexpr double rate = 48000.0;
constexpr float tolerance = 1e-6f;
constexpr std::uint8_t g2 = 43;
constexpr std::uint8_t a2 = 45;
constexpr std::uint8_t b2 = 47;
constexpr std::uint8_t d3 = 50;

EngineConfig manual_config()
{
    EngineConfig config = pun::test::manual_pitch_cache({}, 0);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    return config;
}

// Four partials with their own phases (a shifter changes them), 2 s.
std::vector<float> partials(double phase)
{
    std::vector<float> w(96000);
    for (std::size_t i = 0; i < w.size(); ++i) {
        const double t = 2.0 * std::numbers::pi * static_cast<double>(i) / rate;
        w[i] = static_cast<float>(0.4 * std::sin(98.0 * t + phase) + 0.3 * std::sin(196.0 * t + 1.0) +
                                  0.2 * std::sin(301.0 * t + 2.0) + 0.1 * std::sin(587.0 * t));
    }
    return w;
}

struct Sound {
    std::shared_ptr<const Sample> sample;
    std::uint8_t root = g2;
    bool looped = false;
};

Sound mono(std::uint8_t root) { return {Sample::make_mono(rate, partials(0.0)), root, false}; }

Sound looped_stereo(std::uint8_t root)
{
    const std::vector<float> l = partials(0.0);
    const std::vector<float> r = partials(0.7);
    return {Sample::make_stereo(rate, l, r), root, true};
}

// An engine playing `sound` on track 0 (instant envelope), with GLIDE (TIME
// 50 ms) or without, and copies of `keys`.
struct Rig {
    Engine engine{manual_config()};
    std::vector<float> out;
    Rig(const Sound& sound, bool glide, const std::vector<std::uint8_t>& keys)
    {
        engine.set_master_limit_on(false);
        engine.prepare(rate, 128);
        auto snapshot = pun::test::sampler_snapshot(sound.sample, sound.root, pun::test::instant_envelope());
        if (sound.looped) {
            snapshot->zone.loop.on = true;
            snapshot->zone.loop.start = 24000;
            snapshot->zone.loop.end = 48000;
        }
        engine.publish(0, std::move(snapshot));
        if (glide) {
            REQUIRE(engine.set_track_midi_fx(0, 0, MidiFxType::glide));
            REQUIRE(engine.set_track_midi_fx_param(0, 0, GlideMidiEffect::time, 50.0f));
        }
        if (!keys.empty()) {
            (void)pun::test::fill_pitch_cache(engine, keys);
        }
        run(256);
    }
    void key(std::uint8_t note, bool down)
    {
        REQUIRE(engine.push_command(down ? Command::make_note_on(note, 1.0f, 0, 0) : Command::make_note_off(note, 0, 0)));
    }
    // Renders `frames` frames (blocks of `block`), keeping the left channel.
    void run(std::size_t frames, std::uint32_t block = 128)
    {
        std::vector<float> l(block);
        std::vector<float> r(block);
        for (std::size_t done = 0; done < frames;) {
            const auto n = static_cast<std::uint32_t>(std::min<std::size_t>(block, frames - done));
            float* outputs[] = {l.data(), r.data()};
            engine.render(outputs, 2, n);
            out.insert(out.end(), l.begin(), l.begin() + n);
            done += n;
            Event e{};
            while (engine.pop_event(e)) {
            }
        }
    }
    [[nodiscard]] VoiceInfo voice() const
    {
        for (std::size_t s = 0; s < engine.voices().voice_count(); ++s) {
            const VoiceInfo v = engine.voices().info(s);
            if (v.stage != AmpEnvelope::Stage::idle) {
                return v;
            }
        }
        return {};
    }
};

// The largest difference of a and b over [from, to).
float max_diff(const std::vector<float>& a, const std::vector<float>& b, std::size_t from, std::size_t to)
{
    float m = 0.0f;
    for (std::size_t i = from; i < to; ++i) {
        m = std::max(m, std::fabs(a[i] - b[i]));
    }
    return m;
}

float max_step(const std::vector<float>& v, std::size_t from, std::size_t to)
{
    float m = 0.0f;
    for (std::size_t i = from; i < to; ++i) {
        m = std::max(m, std::fabs(v[i] - v[i - 1]));
    }
    return m;
}

double rms(const std::vector<float>& v, std::size_t from, std::size_t n)
{
    double s = 0.0;
    for (std::size_t i = from; i < from + n; ++i) {
        s += static_cast<double>(v[i]) * v[i];
    }
    return std::sqrt(s / static_cast<double>(n));
}

// The level holds over [from, to): windows of 873 frames (four periods of
// the lowest partial and a bit) within [low, high] x `steady`.
void level_holds(const std::vector<float>& v, std::size_t from, std::size_t to, double steady, double low,
                 double high)
{
    for (std::size_t at = from; at + 873 <= to; at += 64) {
        INFO("at " << at);
        const double level = rms(v, at, 873);
        CHECK(level > low * steady);
        CHECK(level < high * steady);
    }
}

} // namespace

TEST_CASE("glide lands: G2 -> B2 -> back to G2 each end as a plain voice of the note, at the same position",
          "[midi-fx][glide][engine]")
{
    struct Case {
        const char* name;
        Sound sound;
    };
    for (const Case& c : {Case{"from the root (G2)", mono(g2)}, Case{"cached keys (root A2)", mono(a2)},
                          Case{"cached keys, a looped stereo sound", looped_stereo(a2)}}) {
        INFO(c.name);
        std::vector<std::uint8_t> keys;
        for (const std::uint8_t k : {g2, b2}) {
            if (k != c.sound.root) {
                keys.push_back(k);
            }
        }
        Rig glide(c.sound, true, keys);
        Rig ref_g(c.sound, false, keys);
        Rig ref_b(c.sound, false, keys);
        const auto all = [&](std::size_t frames) {
            glide.run(frames);
            ref_g.run(frames);
            ref_b.run(frames);
        };
        all(744);
        glide.key(g2, true);
        ref_g.key(g2, true);
        ref_b.key(b2, true);
        all(4000);
        const KeySource g_source = c.sound.root == g2 ? KeySource::root : KeySource::cached;
        CHECK(glide.voice().source == g_source);
        const std::size_t slide_b = glide.out.size();
        glide.key(b2, true); // G2 held: legato up
        all(1024);
        CHECK(glide.voice().source == KeySource::live);
        CHECK(glide.voice().will_land);
        CHECK(glide.engine.voices().live_shifters_in_use() == 1);
        all(5120);
        // Landed on B2's copy: no shifter, and B2 as a key press plays it.
        VoiceInfo v = glide.voice();
        CHECK(v.source == KeySource::cached);
        CHECK(v.note == b2);
        CHECK_FALSE(v.will_land);
        CHECK_FALSE(v.landing);
        CHECK(glide.engine.voices().live_shifters_in_use() == 0);
        const std::size_t landed_b = glide.out.size();
        all(4000);
        CHECK(max_diff(glide.out, ref_b.out, landed_b, glide.out.size()) < tolerance);
        // No gap or jump in level from the slide to the landing.
        const double steady = rms(ref_g.out, slide_b - 2048, 2048);
        level_holds(glide.out, slide_b, landed_b, steady, 0.6, 1.5);
        // B2 let go: back to G2, which is still held.
        const std::size_t slide_g = glide.out.size();
        glide.key(b2, false);
        all(1024);
        CHECK(glide.voice().source == KeySource::live);
        CHECK(glide.voice().note == g2);
        all(5120);
        v = glide.voice();
        CHECK(v.source == g_source);
        CHECK(v.note == g2);
        CHECK(glide.engine.voices().live_shifters_in_use() == 0);
        const std::size_t landed_g = glide.out.size();
        all(4000);
        CHECK(max_diff(glide.out, ref_g.out, landed_g, glide.out.size()) < tolerance);
        level_holds(glide.out, slide_g, landed_g, steady, 0.6, 1.5);
        // No click: no step between frames larger than the sound's own (B2 a bit steeper).
        const float own = max_step(ref_g.out, slide_b - 4096, slide_b);
        CHECK(max_step(glide.out, slide_b, landed_g) < 2.0f * own);
        // Before the slide, the same G2 too.
        CHECK(max_diff(glide.out, ref_g.out, 0, slide_b) < tolerance);
    }
}

TEST_CASE("glide lands: a new slide during the landing's crossfade goes back to the shifter and lands on its note",
          "[midi-fx][glide][engine]")
{
    const Sound sound = mono(g2);
    Rig glide(sound, true, {b2, d3});
    Rig ref_d(sound, false, {b2, d3});
    const auto all = [&](std::size_t frames, std::uint32_t block = 128) {
        glide.run(frames, block);
        ref_d.run(frames, block);
    };
    all(744);
    glide.key(g2, true);
    ref_d.key(d3, true);
    all(4000);
    const std::size_t slide = glide.out.size();
    glide.key(b2, true);
    // To the crossfade, then a third of the way into it.
    std::size_t waited = 0;
    while (!glide.voice().landing && waited < 12000) {
        all(32, 32);
        waited += 32;
    }
    REQUIRE(glide.voice().landing);
    all(160, 32);
    REQUIRE(glide.voice().landing);
    glide.key(d3, true); // B2 (and G2) held: legato on to D3
    all(32, 32);
    VoiceInfo v = glide.voice();
    CHECK(v.note == d3);
    CHECK(v.source == KeySource::live); // still on its shifter, fading back to it
    CHECK(v.landing);
    CHECK(glide.engine.voices().live_shifters_in_use() == 1);
    all(480, 32); // the crossfade back is done: the slide to D3 goes on, to land on D3
    v = glide.voice();
    CHECK(v.source == KeySource::live);
    CHECK_FALSE(v.landing);
    CHECK(v.will_land);
    all(6144);
    v = glide.voice();
    CHECK(v.source == KeySource::cached);
    CHECK(v.note == d3);
    CHECK(glide.engine.voices().live_shifters_in_use() == 0);
    const std::size_t landed = glide.out.size();
    all(4000);
    CHECK(max_diff(glide.out, ref_d.out, landed, glide.out.size()) < tolerance);
    // No gap through both crossfades.
    const double steady = rms(glide.out, slide - 2048, 2048);
    level_holds(glide.out, slide, landed, steady, 0.6, 1.5);
}

TEST_CASE("glide lands: a key with no copy yet stays on the shifter, then lands clean once it is cached",
          "[midi-fx][glide][engine]")
{
    const Sound sound = mono(g2);
    Rig glide(sound, true, {});
    Rig ref_b(sound, false, {b2});
    const auto all = [&](std::size_t frames) {
        glide.run(frames);
        ref_b.run(frames);
    };
    all(744);
    glide.key(g2, true);
    ref_b.key(b2, true);
    all(2048);
    glide.key(b2, true); // no copy of B2: it slides and stays on the shifter
    all(8192);
    VoiceInfo v = glide.voice();
    CHECK(v.source == KeySource::live);
    CHECK(v.note == b2);
    CHECK(v.glide_left == 0);
    CHECK_FALSE(v.will_land);
    CHECK_FALSE(v.landing);
    CHECK(glide.engine.voices().live_shifters_in_use() == 1);
    // The landing asked for B2's copy.
    CHECK(glide.engine.pitch_cache().render_all() == 1);
    all(256);
    glide.key(b2, false); // back to G2, the root: lands
    all(6144);
    v = glide.voice();
    CHECK(v.source == KeySource::root);
    CHECK(glide.engine.voices().live_shifters_in_use() == 0);
    glide.key(b2, true); // B2 again: lands on its copy now
    all(6144);
    v = glide.voice();
    CHECK(v.source == KeySource::cached);
    CHECK(v.note == b2);
    CHECK(glide.engine.voices().live_shifters_in_use() == 0);
    const std::size_t landed = glide.out.size();
    all(4000);
    CHECK(max_diff(glide.out, ref_b.out, landed, glide.out.size()) < tolerance);
}

TEST_CASE("glide lands: a VARISPEED zone slides its rate and ends reading as a key press of its note",
          "[midi-fx][glide][keymap][varispeed]")
{
    // A VARISPEED keymap zone never uses a shifter (ADR 0307): after the
    // slides it reads its sample at the landed note's rate, from where it is.
    KeymapZone kz;
    kz.sample = Sample::make_mono(rate, partials(0.0));
    kz.key_lo = 0;
    kz.key_hi = 127;
    kz.root_key = a2;
    kz.varispeed = true;
    SamplerZone z;
    z.keymap = Keymap::make({kz});
    z.amp = pun::test::instant_envelope();
    z.resampler = ResamplerKind::linear;
    const auto pool_for = [&](VoicePool& pool) {
        pool.prepare(rate);
        pool.set_direction(z.direction);
        pool.set_loop(z);
        pool.set_balance(z);
        pool.set_envelope(z);
        pool.set_filter(z);
        pool.set_fm(z);
    };
    const auto first = [](const VoicePool& pool) {
        for (std::size_t s = 0; s < pool.voice_count(); ++s) {
            if (pool.info(s).stage != AmpEnvelope::Stage::idle) {
                return pool.info(s);
            }
        }
        return VoiceInfo{};
    };
    VoicePool fresh(4, 2, 2);
    pool_for(fresh);
    REQUIRE(fresh.note_on(z, nullptr, nullptr, g2, 1.0f, 0) == KeySource::root);
    const double g2_rate = first(fresh).rate;

    VoicePool pool(4, 2, 2);
    pool_for(pool);
    std::vector<float> l(4096);
    std::vector<float> r(4096);
    REQUIRE(pool.note_on(z, nullptr, nullptr, g2, 1.0f, 0) == KeySource::root);
    std::int64_t now = 0;
    const auto run = [&](std::uint32_t frames) {
        for (std::uint32_t done = 0; done < frames; done += 128) {
            std::fill(l.begin(), l.end(), 0.0f);
            pool.render(l.data(), r.data(), 128, now);
            now += 128;
        }
    };
    run(2048);
    REQUIRE(pool.legato(0, z, nullptr, g2, b2, 2400, now));
    run(4096);
    REQUIRE(pool.legato(0, z, nullptr, b2, g2, 2400, now));
    run(4096);
    const VoiceInfo v = first(pool);
    CHECK(v.source == KeySource::root);
    CHECK(v.varispeed);
    CHECK(v.note == g2);
    CHECK(v.glide_left == 0);
    CHECK(v.rate == g2_rate);
    CHECK(pool.live_shifters_in_use() == 0);
    // What it plays from here: the sample read at G2's rate from its position.
    std::fill(l.begin(), l.end(), 0.0f);
    pool.render(l.data(), r.data(), 2048, now);
    const LinearResampler read;
    double p = v.position;
    float m = 0.0f;
    for (std::size_t i = 0; i < 2048; ++i) {
        m = std::max(m, std::fabs(l[i] - read.read(kz.sample->channel(0), p, v.rate) * v.out_left));
        p += v.rate;
    }
    CHECK(m < tolerance);
}

TEST_CASE("glide lands: landings don't allocate or lock", "[midi-fx][glide][engine][realtime][rt-guard]")
{
    if constexpr (audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        EngineConfig config = manual_config();
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        engine.set_master_limit_on(false);
        engine.prepare(rate, 128);
        engine.publish(0, pun::test::sampler_snapshot(Sample::make_mono(rate, partials(0.0)), g2,
                                                      pun::test::instant_envelope()));
        REQUIRE(engine.set_track_midi_fx(0, 0, MidiFxType::glide));
        REQUIRE(engine.set_track_midi_fx_param(0, 0, GlideMidiEffect::time, 20.0f));
        (void)pun::test::fill_pitch_cache(engine, {b2, d3});
        const auto run = [&](std::size_t frames) {
            std::vector<float> l(128);
            std::vector<float> r(128);
            float* outputs[] = {l.data(), r.data()};
            for (std::size_t done = 0; done < frames; done += 128) {
                engine.render(outputs, 2, 128);
                Event e{};
                while (engine.pop_event(e)) {
                }
            }
        };
        run(256);
        REQUIRE(engine.push_command(Command::make_note_on(g2, 1.0f, 0, 0)));
        std::size_t landings = 0;
        const std::uint8_t keys[] = {b2, d3, b2, a2, d3, b2}; // A2: no copy, stays on its shifter
        for (int round = 0; round < 12; ++round) {
            const std::uint8_t k = keys[round % 6];
            REQUIRE(engine.push_command(Command::make_note_on(k, 1.0f, 0, 0)));
            // Some rounds land, some slide again mid-crossfade.
            run(round % 3 == 2 ? 1920 : 4096);
            REQUIRE(engine.push_command(Command::make_note_off(k, 0, 0)));
            run(round % 3 == 2 ? 1920 : 4096);
            landings += engine.voices().live_shifters_in_use() == 0 ? 1 : 0;
        }
        CHECK(landings > 0);
        CHECK(log.total() == 0);
        CHECK(engine.dropped_events() == 0);
    } else {
        SUCCEED("guard compiled out in release builds");
    }
}
