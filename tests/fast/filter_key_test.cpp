// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Cutoff KEY (issue #440, ADR 0462): the SHAPE filter's cutoff follows the
// played note, shifted by an offset of -48..+48 semitones, clamped to the
// cutoff range. GLIDE's slide and VARI (where a pitch bend goes) move it per
// note, smoothly; B Offset doesn't. A resonant peak sits on the note in a
// render. HZ renders exactly as before whatever KEY's offset is. A modulator
// on Cutoff moves the offset in KEY (a constant macro renders as the zone
// set to its value). All of it under the audio-thread guard.

#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/midi_fx.hpp>
#include <pun/engine/mod_matrix.hpp>
#include <pun/engine/mod_params.hpp>
#include <pun/engine/mod_readout.hpp>
#include <pun/engine/voice_filter.hpp>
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

double note_hz(double note)
{
    return 440.0 * std::exp2((note - 69.0) / 12.0);
}

SamplerZone key_zone(double offset, OscWave wave = OscWave::saw, float reso = 0.2f)
{
    SamplerZone z;
    z.osc.wave = wave;
    z.amp = pun::test::instant_envelope();
    z.filter.type = FilterType::low_pass;
    z.filter.cutoff_hz = 777.0; // HZ's, kept
    z.filter.key = true;
    z.filter.key_offset = offset;
    z.filter.resonance = reso;
    return z;
}

// The first sounding slot's filter cutoff now (Hz).
double cutoff(const VoicePool& pool)
{
    for (std::size_t s = 0; s < pool.voice_count(); ++s) {
        const VoiceInfo v = pool.info(s, SoundSlot::a);
        if (v.stage != AmpEnvelope::Stage::idle) {
            return v.filter_cutoff_hz;
        }
    }
    return 0.0;
}

double semitones(double hz, double ref)
{
    return 12.0 * std::log2(hz / ref);
}

// Renders `frames` from `now` into l / r, in blocks of `block`.
void run(VoicePool& pool, std::vector<float>& l, std::vector<float>& r, std::int64_t& now, std::int64_t frames,
         std::uint32_t block = 128)
{
    l.assign(static_cast<std::size_t>(frames), 0.0f);
    r.assign(static_cast<std::size_t>(frames), 0.0f);
    for (std::int64_t done = 0; done < frames;) {
        const auto n = static_cast<std::uint32_t>(std::min<std::int64_t>(block, frames - done));
        pool.render(l.data() + done, r.data() + done, n, now);
        done += n;
        now += n;
    }
}

// The power of `x` around `hz`: the mean of the DFT's power (Goertzel) at
// steps of half its bin spacing within a quarter tone either side.
double band_power(const std::vector<float>& x, double hz)
{
    const double step = 0.5 * rate / static_cast<double>(x.size());
    const double width = hz * (std::exp2(0.5 / 12.0) - 1.0);
    double sum = 0.0;
    int count = 0;
    for (double f = hz - width; f <= hz + width; f += step) {
        const double c = 2.0 * std::cos(2.0 * std::numbers::pi * f / rate);
        double s1 = 0.0;
        double s2 = 0.0;
        for (const float v : x) {
            const double s = static_cast<double>(v) + c * s1 - s2;
            s2 = s1;
            s1 = s;
        }
        sum += s1 * s1 + s2 * s2 - c * s1 * s2;
        ++count;
    }
    return sum / count;
}

std::unique_ptr<ProjectSnapshot> snapshot_of(const SamplerZone& z)
{
    auto s = std::make_unique<ProjectSnapshot>();
    s->zone = z;
    return s;
}

EngineConfig manual_config()
{
    EngineConfig config = pun::test::manual_pitch_cache({}, 0);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    return config;
}

std::vector<float> render(Engine& engine, std::int64_t frames, std::uint32_t size = 128)
{
    std::vector<float> out;
    std::vector<float> left(size);
    std::vector<float> right(size);
    for (std::int64_t done = 0; done < frames;) {
        const auto n = static_cast<std::uint32_t>(std::min<std::int64_t>(size, frames - done));
        float* outputs[] = {left.data(), right.data()};
        engine.render(outputs, 2, n);
        out.insert(out.end(), left.begin(), left.begin() + n);
        done += n;
        Event e{};
        while (engine.pop_event(e)) {
        }
    }
    return out;
}

} // namespace

TEST_CASE("filter KEY: the cutoff is the note's pitch plus the offset, clamped to the range", "[filter][filter-key]")
{
    for (const double offset : {0.0, 12.0, -7.0, 0.5}) {
        for (const int note : {24, 36, 48, 60, 69, 84, 96}) {
            CAPTURE(offset, note);
            VoicePool pool(4, 2, 0);
            pool.prepare(rate);
            const SamplerZone zone = key_zone(offset);
            pool.set_osc(zone);
            REQUIRE(pool.note_on(zone, nullptr, nullptr, static_cast<std::uint8_t>(note), 1.0f, 0) == KeySource::osc);
            CHECK(cutoff(pool) == Approx(note_hz(note + offset)).epsilon(1e-9)); // from the note on
            std::vector<float> l;
            std::vector<float> r;
            std::int64_t now = 0;
            run(pool, l, r, now, 4800);
            CHECK(cutoff(pool) == Approx(note_hz(note + offset)).epsilon(1e-9)); // and held there
        }
    }
    // Clamped: 20 Hz at the bottom, 0.49 x the rate (under 20 kHz) at the top.
    const auto at = [](int note, double offset, double sample_rate) {
        VoicePool pool(4, 2, 0);
        pool.prepare(sample_rate);
        const SamplerZone zone = key_zone(offset);
        pool.set_osc(zone);
        REQUIRE(pool.note_on(zone, nullptr, nullptr, static_cast<std::uint8_t>(note), 1.0f, 0) == KeySource::osc);
        return cutoff(pool);
    };
    CHECK(at(24, -48.0, rate) == Approx(20.0).epsilon(1e-9));
    CHECK(at(120, 48.0, rate) == Approx(20000.0).epsilon(1e-9));
    CHECK(at(120, 48.0, 32000.0) == Approx(0.49 * 32000.0).epsilon(1e-9));

    // The offset itself is clamped to +-48 (and NaN is 0).
    CHECK(VoiceFilter::key_octaves(60.0) == 4.0);
    CHECK(VoiceFilter::key_octaves(-60.0) == -4.0);
    CHECK(VoiceFilter::key_octaves(std::nan("")) == 0.0);
    // B Offset doesn't move it: one filter serves A and B, at the key.
    SamplerZone ab = key_zone(0.0);
    ab.b.osc.wave = OscWave::sine;
    ab.b_offset_semitones = 7;
    VoicePool pool(4, 2, 0);
    pool.prepare(rate);
    pool.set_osc(ab);
    REQUIRE(pool.note_on(ab, nullptr, nullptr, 60, 1.0f, 0) == KeySource::osc);
    CHECK(cutoff(pool) == Approx(note_hz(60.0)).epsilon(1e-9));
}

TEST_CASE("filter KEY: Env sweeps in octaves from the note's cutoff", "[filter][filter-key]")
{
    SamplerZone zone = key_zone(0.0);
    zone.filter.env_octaves = 2.0;
    zone.filter.envelope = {0.0, 10.0, 1.0f, 0.1}; // at once to 1, held
    VoicePool pool(4, 2, 0);
    pool.prepare(rate);
    pool.set_osc(zone);
    REQUIRE(pool.note_on(zone, nullptr, nullptr, 48, 1.0f, 0) == KeySource::osc);
    std::vector<float> l;
    std::vector<float> r;
    std::int64_t now = 0;
    run(pool, l, r, now, 2400);
    CHECK(cutoff(pool) == Approx(note_hz(48.0 + 24.0)).epsilon(1e-6));
}

TEST_CASE("filter KEY: a resonant low pass rings on the note (and an octave up at +12 ST)", "[filter][filter-key]")
{
    for (const double offset : {0.0, 12.0}) {
        for (const int note : {48, 57, 64}) {
            CAPTURE(offset, note);
            VoicePool pool(4, 2, 0);
            pool.prepare(rate);
            const SamplerZone zone = key_zone(offset, OscWave::noise, 0.95f);
            pool.set_osc(zone);
            REQUIRE(pool.note_on(zone, nullptr, nullptr, static_cast<std::uint8_t>(note), 1.0f, 0) == KeySource::osc);
            std::vector<float> l;
            std::vector<float> r;
            std::int64_t now = 0;
            run(pool, l, r, now, 48000);
            // The loudest semitone from an octave under the expected peak to one
            // over: the expected one.
            const double expected = note_hz(note + offset);
            int loudest = 0;
            double best = 0.0;
            for (int st = -12; st <= 12; ++st) {
                const double hz = expected * std::exp2(st / 12.0);
                const double p = band_power(l, hz);
                if (p > best) {
                    best = p;
                    loudest = st;
                }
            }
            CHECK(loudest == 0);
            // HZ at a fixed 1 kHz instead: the peak is there, not on the note.
            SamplerZone hz_zone = zone;
            hz_zone.filter.key = false;
            hz_zone.filter.cutoff_hz = 1000.0;
            VoicePool fixed(4, 2, 0);
            fixed.prepare(rate);
            fixed.set_osc(hz_zone);
            REQUIRE(fixed.note_on(hz_zone, nullptr, nullptr, static_cast<std::uint8_t>(note), 1.0f, 0) == KeySource::osc);
            now = 0;
            run(fixed, l, r, now, 48000);
            CHECK(band_power(l, 1000.0) > 10.0 * band_power(l, expected));
        }
    }
}

TEST_CASE("filter KEY: GLIDE slides the cutoff with the note, smoothly, at any block size", "[filter][filter-key][glide]")
{
    std::vector<double> first;
    for (const std::uint32_t block : {128u, 37u, 1u}) {
        CAPTURE(block);
        const SamplerZone zone = key_zone(12.0);
        VoicePool pool(4, 2, 0);
        pool.prepare(rate);
        pool.set_osc(zone);
        REQUIRE(pool.note_on(zone, nullptr, nullptr, 60, 1.0f, 0) == KeySource::osc);
        std::vector<float> l;
        std::vector<float> r;
        std::int64_t now = 0;
        run(pool, l, r, now, 960, block);
        REQUIRE(pool.legato(0, zone, nullptr, 60, 72, 4800, now));
        // Every 32 frames (the filter's chunk) through the slide and after.
        std::vector<double> curve;
        for (int i = 0; i < 300; ++i) {
            run(pool, l, r, now, 32, block);
            curve.push_back(semitones(cutoff(pool), note_hz(72.0)));
        }
        // Up from 60 + 12 to 72 + 12, never jumping: at most ~0.1 ST a chunk
        // (the slide is 0.08 ST a chunk).
        double step = 0.0;
        for (std::size_t i = 1; i < curve.size(); ++i) {
            step = std::max(step, std::abs(curve[i] - curve[i - 1]));
            CHECK(curve[i] >= curve[i - 1] - 1e-9);
        }
        CHECK(step < 0.1);
        CHECK(curve.front() < 0.5);                       // starting from 60's (+12 ST: 72's - 12)
        CHECK(curve[74] == Approx(6.0 + 12.0 - 12.0 + 0.0).margin(0.8)); // half-way (2400 frames): about 66's
        CHECK(curve.back() == Approx(12.0).margin(1e-6)); // landed: 72's + 12
        if (first.empty()) {
            first = curve;
        } else {
            for (std::size_t i = 0; i < curve.size(); ++i) {
                CHECK(curve[i] == Approx(first[i]).margin(1e-9)); // the same whatever the blocks
            }
        }
    }
}

TEST_CASE("filter KEY: VARI (where a pitch bend goes) moves the cutoff with the pitch", "[filter][filter-key][vari]")
{
    const SamplerZone zone = key_zone(0.0);
    VoicePool pool(4, 2, 0);
    pool.prepare(rate);
    pool.set_osc(zone);
    REQUIRE(pool.note_on(zone, nullptr, nullptr, 57, 1.0f, 0) == KeySource::osc);
    std::vector<float> l;
    std::vector<float> r;
    std::int64_t now = 0;
    run(pool, l, r, now, 480);
    CHECK(cutoff(pool) == Approx(note_hz(57.0)).epsilon(1e-9));
    // A whole tone up, as a bend of +2 semitones on VARI gives.
    pool.set_vari(0, std::exp2(2.0 / 12.0));
    double last = cutoff(pool);
    double step = 0.0;
    for (int i = 0; i < 200; ++i) {
        run(pool, l, r, now, 32);
        const double c = cutoff(pool);
        step = std::max(step, std::abs(semitones(c, last)));
        last = c;
    }
    CHECK(step < 0.25); // glides (VARI's 20 ms, then the filter's 5 ms), no jump
    CHECK(cutoff(pool) == Approx(note_hz(59.0)).epsilon(1e-6));
    // HZ doesn't follow it.
    SamplerZone hz = zone;
    hz.filter.key = false;
    hz.filter.cutoff_hz = 1000.0;
    pool.set_filter(0, hz.filter);
    run(pool, l, r, now, 4800);
    CHECK(cutoff(pool) == Approx(1000.0).epsilon(1e-6));
}

TEST_CASE("filter HZ: KEY's offset changes nothing; the voice filter ignores the note", "[filter][filter-key]")
{
    // Through the pool: HZ with any KEY offset renders bit for bit as with 0.
    const auto play = [](double offset) {
        SamplerZone zone = key_zone(offset, OscWave::saw, 0.7f);
        zone.filter.key = false;
        zone.filter.cutoff_hz = 1500.0;
        zone.filter.env_octaves = 1.5;
        zone.filter.envelope = {0.01, 0.2, 0.3f, 0.1};
        VoicePool pool(4, 2, 0);
        pool.prepare(rate);
        pool.set_osc(zone);
        REQUIRE(pool.note_on(zone, nullptr, nullptr, 50, 1.0f, 0) == KeySource::osc);
        std::vector<float> l;
        std::vector<float> r;
        std::int64_t now = 0;
        run(pool, l, r, now, 1000);
        REQUIRE(pool.legato(0, zone, nullptr, 50, 62, 2000, now));
        std::vector<float> out = l;
        run(pool, l, r, now, 6000, 77);
        out.insert(out.end(), l.begin(), l.end());
        return out;
    };
    const auto zero = play(0.0);
    CHECK(play(30.0) == zero);
    CHECK(play(-48.0) == zero);
    // The filter alone: in HZ the note's pitch is not read.
    FilterSettings s;
    s.type = FilterType::band_pass;
    s.cutoff_hz = 800.0;
    s.resonance = 0.6f;
    s.env_octaves = -1.0;
    const FilterTargets t = VoiceFilter::targets(s, rate);
    VoiceFilter a;
    VoiceFilter b;
    a.start(t, 0.5f);
    b.start(t, 0.5f, 11.3);
    std::vector<float> xa(VoiceFilter::chunk);
    std::vector<float> xb(VoiceFilter::chunk);
    std::uint32_t seed = 7u;
    for (int c = 0; c < 50; ++c) {
        for (std::uint32_t i = 0; i < VoiceFilter::chunk; ++i) {
            seed = seed * 1664525u + 1013904223u;
            xa[i] = xb[i] = static_cast<float>(seed >> 9) / 4194304.0f - 1.0f;
        }
        a.begin_chunk(t, 0.25f);
        b.begin_chunk(t, 0.25f, 7.0 + c);
        a.process<false>(xa.data(), xa.data(), VoiceFilter::chunk);
        b.process<false>(xb.data(), xb.data(), VoiceFilter::chunk);
        REQUIRE(xa == xb);
    }
}

TEST_CASE("filter KEY: a modulator on Cutoff moves the offset; a constant macro renders as the zone set to it",
          "[filter][filter-key][modulation]")
{
    const auto play = [](const SamplerZone& zone, bool modulated, float depth) {
        Engine engine(manual_config());
        engine.set_master_limit_on(false); // bit-exact MAIN
        engine.prepare(rate, 512);
        engine.publish(0, snapshot_of(zone));
        if (modulated) {
            ModulatorSettings m = default_modulator_settings(ModType::macro);
            m.values[static_cast<std::size_t>(MacroSetting::value)] = 1.0f;
            m.values[static_cast<std::size_t>(MacroSetting::smoothing_ms)] = 0.0f;
            REQUIRE(engine.set_modulator(0, m) == ModResult::ok);
            ModAssignment a;
            a.modulator = 0;
            a.target = sound_address(0, SoundParam::cutoff);
            a.from = 0.0f;
            a.to = depth;
            REQUIRE(engine.assign_modulation(a) == ModResult::ok);
        }
        REQUIRE(engine.push_command(Command::make_note_on(52, 1.0f)));
        return render(engine, 9600);
    };
    const SamplerZone zone = key_zone(0.0, OscWave::saw, 0.6f);
    for (const float depth : {0.25f, -0.125f}) {
        CAPTURE(depth);
        // In KEY the range is the offset's: 0.25 of -48..+48 is +24 ST.
        SamplerZone set = zone;
        set.filter.key_offset = mod_from_unit(sound_cutoff_key_spec, mod_to_unit(sound_cutoff_key_spec, 0.0f) + depth);
        CHECK(set.filter.key_offset == Approx(depth * 96.0));
        const auto got = play(zone, true, depth);
        CHECK(got == play(set, false, 0.0f));
        CHECK_FALSE(got == play(zone, false, 0.0f));
    }
    // The readout's kind says KEY, so the offset reads in semitones.
    CHECK(mod_target_spec(sound_address(0, SoundParam::cutoff), sound_cutoff_key_kind) == &sound_cutoff_key_spec);
    CHECK(mod_target_spec(sound_address(0, SoundParam::cutoff), 0) == &sound_cutoff_spec);
    CHECK(mod_display_value(sound_address(0, SoundParam::cutoff), sound_cutoff_key_kind, 0.625f) == Approx(12.0f));
    {
        Engine engine(manual_config());
        engine.prepare(rate, 512);
        engine.publish(0, snapshot_of(zone));
        REQUIRE(engine.set_modulator(0, default_modulator_settings(ModType::macro)) == ModResult::ok);
        ModAssignment a;
        a.modulator = 0;
        a.target = sound_address(0, SoundParam::cutoff);
        a.to = 0.5f;
        REQUIRE(engine.assign_modulation(a) == ModResult::ok);
        (void)render(engine, 2048);
        const ModReadout& r = engine.mod_readout();
        REQUIRE(r.count >= 1);
        CHECK(r.assignments[0].kind == sound_cutoff_key_kind);
        CHECK(r.assignments[0].base == Approx(0.5f)); // 0 ST: the middle of -48..+48
    }
}

TEST_CASE("filter KEY: notes with GLIDE and VARI moving under the audio-thread guard",
          "[filter][filter-key][engine][realtime][rt-guard]")
{
    if constexpr (audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        EngineConfig config = manual_config();
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        engine.prepare(rate, 128);
        for (std::size_t t = 0; t < 4; ++t) {
            SamplerZone z = key_zone(static_cast<double>(t) * 5.0 - 7.0, t % 2 == 0 ? OscWave::saw : OscWave::noise, 0.8f);
            z.filter.env_octaves = 1.0;
            engine.publish(t, snapshot_of(z));
            REQUIRE(engine.set_track_midi_fx(t, 0, MidiFxType::glide));
        }
        for (int round = 0; round < 30; ++round) {
            for (std::size_t t = 0; t < 4; ++t) {
                const auto t8 = static_cast<std::uint8_t>(t);
                const auto p = static_cast<std::uint8_t>(40 + (round * 5 + static_cast<int>(t) * 3) % 30);
                REQUIRE(engine.push_command(Command::make_note_on(p, 0.8f, 10, t8)));
                REQUIRE(engine.push_command(Command::make_note_on(static_cast<std::uint8_t>(p + 7), 0.8f, 100, t8)));
                REQUIRE(engine.push_command(Command::make_note_off(p, 200, t8)));
                REQUIRE(engine.push_command(Command::make_note_off(static_cast<std::uint8_t>(p + 7), 400, t8)));
                (void)engine.set_track_vari(t, round % 3 == 0 ? 1.5f : 0.8f);
            }
            (void)render(engine, 4 * 128);
        }
        CHECK(log.total() == 0);
        CHECK(engine.dropped_events() == 0);
    } else {
        SUCCEED("guard compiled out in release builds");
    }
}
