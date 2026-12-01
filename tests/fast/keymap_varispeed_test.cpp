// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// VARISPEED keymap zones (issue #261, ADR 0307): a zone that plays its
// sample at the pitch ratio, like tape, instead of a pitch-cache copy. Its
// loop scales with the rate, so a steady tone looped on whole periods at its
// root has no level dip at the seams on any key (a cached copy keeps the
// sample's length, so its loop goes out of phase and dips: shown here too);
// its pitch is exact, fine tune included; the cache makes no copies and the
// zone takes nothing of the budget; round robins, velocity layers and GLIDE
// work on it; the flag round-trips through the engine's set state; and it
// all runs under the audio-thread guard.

#include "support/realtime_stress.hpp"
#include "support/signal_analysis.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/keymap.hpp>
#include <pun/engine/midi_fx.hpp>
#include <pun/engine/pitch_cache.hpp>
#include <pun/engine/set_state.hpp>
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

KeymapZone zone_of(std::shared_ptr<const Sample> sample, int lo, int hi, int root, bool varispeed, int vlo = 1,
                   int vhi = 127)
{
    KeymapZone z;
    z.sample = std::move(sample);
    z.key_lo = static_cast<std::uint8_t>(lo);
    z.key_hi = static_cast<std::uint8_t>(hi);
    z.vel_lo = static_cast<std::uint8_t>(vlo);
    z.vel_hi = static_cast<std::uint8_t>(vhi);
    z.root_key = static_cast<std::uint8_t>(root);
    z.varispeed = varispeed;
    return z;
}

SamplerZone keymap_zone(std::vector<KeymapZone> zones, ResamplerKind resampler = ResamplerKind::sinc)
{
    SamplerZone z;
    z.keymap = Keymap::make(std::move(zones));
    z.amp = pun::test::instant_envelope();
    z.resampler = resampler;
    return z;
}

struct Pool {
    VoicePool pool{16, 4, 2};
    explicit Pool(const SamplerZone& z)
    {
        pool.prepare(rate);
        pool.set_direction(z.direction);
        pool.set_loop(z);
        pool.set_balance(z);
        pool.set_envelope(z);
        pool.set_filter(z);
        pool.set_fm(z);
    }
};

VoiceInfo first_voice(const VoicePool& pool, SoundSlot layer = SoundSlot::a)
{
    for (std::size_t s = 0; s < pool.voice_count(); ++s) {
        const VoiceInfo v = pool.info(s, layer);
        if (v.stage != AmpEnvelope::Stage::idle) {
            return v;
        }
    }
    return {};
}

// The left channel of `frames` frames from `at`, in blocks of `block`.
std::vector<float> render_left(VoicePool& pool, std::int64_t at, std::size_t frames, std::uint32_t block = 128)
{
    std::vector<float> l(frames, 0.0f);
    std::vector<float> r(frames, 0.0f);
    for (std::size_t done = 0; done < frames;) {
        const auto n = static_cast<std::uint32_t>(std::min<std::size_t>(block, frames - done));
        pool.render(l.data() + done, r.data() + done, n, at + static_cast<std::int64_t>(done));
        done += n;
    }
    return l;
}

EngineConfig manual_config()
{
    EngineConfig config = pun::test::manual_pitch_cache({}, 0);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    return config;
}

// The engine's left output for `frames` frames, in blocks of 128.
std::vector<float> run_left(Engine& engine, std::size_t frames)
{
    std::vector<float> out;
    std::vector<float> l(128);
    std::vector<float> r(128);
    float* outputs[] = {l.data(), r.data()};
    for (std::size_t done = 0; done < frames; done += 128) {
        engine.render(outputs, 2, 128);
        out.insert(out.end(), l.begin(), l.end());
        Event e{};
        while (engine.pop_event(e)) {
        }
    }
    out.resize(frames);
    return out;
}

void publish_keymap(Engine& engine, std::size_t track, std::shared_ptr<const Keymap> km,
                    ResamplerKind resampler = ResamplerKind::sinc)
{
    auto snap = std::make_unique<ProjectSnapshot>();
    snap->zone.keymap = std::move(km);
    snap->zone.amp = pun::test::instant_envelope();
    snap->zone.resampler = resampler;
    engine.publish(track, std::move(snap));
}

// A steady synthesized tone, as the LO-FI pack's held sounds: 400 Hz (a
// period of exactly 120 frames at 48 kHz), 8 harmonics at 1/k, 1.5 s.
// Its loop, 24000-36000, is 100 whole periods, with a 25 ms X-Fade.
std::shared_ptr<const Sample> steady_tone()
{
    std::vector<float> v(72000);
    for (std::size_t i = 0; i < v.size(); ++i) {
        double s = 0.0;
        for (int k = 1; k <= 8; ++k) {
            s += 0.12 / k * std::sin(2.0 * std::numbers::pi * k * static_cast<double>(i % 120) / 120.0 + 1.3 * k);
        }
        v[i] = static_cast<float>(s);
    }
    return Sample::make_mono(rate, v);
}

KeymapZone steady_zone(bool varispeed)
{
    KeymapZone z = zone_of(steady_tone(), 0, 127, 60, varispeed);
    z.loop.on = true;
    z.loop.start = 24000;
    z.loop.end = 36000;
    z.loop.crossfade_ms = 25.0;
    return z;
}

// The deepest dip of the level (RMS over about 4 periods of `hz`, every 16
// frames) under its median, in dB (<= 0), over `x` from frame `from`.
double level_dip_db(const std::vector<float>& x, std::size_t from, double hz)
{
    const auto window = static_cast<std::size_t>(std::lround(4.0 * rate / hz));
    std::vector<double> levels;
    for (std::size_t at = from; at + window <= x.size(); at += 16) {
        double sum = 0.0;
        for (std::size_t i = at; i < at + window; ++i) {
            sum += static_cast<double>(x[i]) * x[i];
        }
        levels.push_back(std::sqrt(sum / static_cast<double>(window)));
    }
    std::vector<double> sorted = levels;
    std::sort(sorted.begin(), sorted.end());
    const double median = sorted[sorted.size() / 2];
    return 20.0 * std::log10(sorted.front() / median);
}

// The mean frequency over [from, from + n), from upward zero crossings.
double frequency(const std::vector<float>& v, std::size_t from, std::size_t n)
{
    return pun::test::estimate_frequency(std::span<const float>(v).subspan(from, n), rate);
}

double semitones_of(double hz) { return 69.0 + 12.0 * std::log2(hz / 440.0); }

} // namespace

TEST_CASE("varispeed: a steady tone looped at its root has no level dip at the seams +-7 semitones; a cached copy "
          "dips",
          "[keymap][varispeed][engine]")
{
    // Long enough for 5 or more passes through the loop at -7 (0.667 x).
    constexpr std::size_t frames = 130000;
    for (const int key : {53, 67}) {
        INFO("key " << key);
        const double ratio = std::exp2((key - 60) / 12.0);
        const double hz = 400.0 * ratio;
        double dips[2] = {0.0, 0.0};
        for (const bool varispeed : {true, false}) {
            Engine engine(manual_config());
            engine.set_master_limit_on(false);
            engine.prepare(rate, 128);
            const auto km = Keymap::make({steady_zone(varispeed)});
            publish_keymap(engine, 0, km);
            PitchCache& cache = engine.pitch_cache(0, SoundSlot::a);
            engine.request_pitch_keys(std::vector<std::uint8_t>{static_cast<std::uint8_t>(key)});
            CHECK(cache.render_all() == (varispeed ? 0u : 1u));
            (void)run_left(engine, 128); // the copy is picked up
            REQUIRE(engine.push_command(Command::make_note_on(static_cast<std::uint8_t>(key), 1.0f)));
            const std::vector<float> out = run_left(engine, frames);
            const VoiceInfo v = engine.voices().info(0, SoundSlot::a);
            CHECK(v.stage != AmpEnvelope::Stage::idle); // looping still
            CHECK(v.source == (varispeed ? KeySource::root : KeySource::cached));
            CHECK(v.varispeed == varispeed);
            CHECK(v.loop.start == 24000.0); // in the sample's frames: the loop scales with the rate
            CHECK(v.loop.end == 36000.0);
            if (varispeed) {
                CHECK(v.rate == Approx(ratio).epsilon(1e-12));
                CHECK(v.position >= 24000.0 - 1200.0);
                CHECK(v.position < 36000.0);
            }
            // Past the note's first 0.1 s; at least 5 seams in what follows.
            dips[varispeed ? 0 : 1] = level_dip_db(out, 4800, hz);
        }
        WARN("key " << key << " (" << key - 60 << " semitones): the level's deepest dip, VARISPEED " << dips[0]
                    << " dB, cached copy " << dips[1] << " dB");
        CHECK(dips[0] > -0.2);  // VARISPEED: whole periods at every key, no dip
        CHECK(dips[1] < -1.0);  // the copy's loop jumps in phase at each seam
        CHECK(dips[1] < dips[0] - 1.0);
    }
}

TEST_CASE("varispeed: a zone plays at 2^((key - root + fine) / 12) its rate, in tune; its length follows",
          "[keymap][varispeed][voice-pool]")
{
    // A 440 Hz sine of 1 s rooted on A4 (69), 30 cents sharp.
    KeymapZone a = zone_of(pun::test::sine_sample(440.0, rate, 1.0, 0.5), 0, 127, 69, true);
    a.fine_tune_cents = 30.0;
    const SamplerZone z = keymap_zone({a});
    for (const int key : {57, 62, 69, 76, 81}) {
        INFO("key " << key);
        for (const ResamplerKind resampler : {ResamplerKind::sinc, ResamplerKind::linear}) {
            SamplerZone y = z;
            y.resampler = resampler;
            Pool p(y);
            // Not the selected track and no cache: VARISPEED needs neither.
            CHECK(p.pool.note_on(0, y, false, nullptr, nullptr, nullptr, static_cast<std::uint8_t>(key), 1.0f, 0) ==
                  KeySource::root);
            const double shift = key - 69 + 0.3;
            const double ratio = std::exp2(shift / 12.0);
            const VoiceInfo v = first_voice(p.pool);
            CHECK(v.source == KeySource::root);
            CHECK(v.varispeed);
            CHECK(v.keymap_zone == 0);
            CHECK(v.shift_semitones == Approx(shift).margin(1e-12));
            CHECK(v.rate == Approx(ratio).epsilon(1e-12));
            const auto out = render_left(p.pool, 0, 60000);
            const double hz = frequency(out, 1000, 16000);
            CHECK(std::abs(pun::test::cents_between(hz, pun::test::note_frequency(key + 0.3))) < 0.2);
            // The sound lasts 1 s / the ratio (a note's length follows its pitch).
            const auto ends = static_cast<std::size_t>(48000.0 / ratio);
            if (ends + 2 < out.size()) {
                CHECK(out[ends - p.pool.declick_frames() - 2] != 0.0f);
                CHECK(pun::test::all_zero(std::span<const float>(out).subspan(ends + 2)));
                CHECK(p.pool.active_voices() == 0);
            }
        }
    }
}

TEST_CASE("varispeed: round robins and velocity layers pick VARISPEED zones as any, each at its own ratio",
          "[keymap][varispeed][voice-pool]")
{
    const auto s = pun::test::sine_sample(440.0, rate, 0.5, 0.25);
    KeymapZone rr0 = zone_of(s, 0, 127, 60, true, 1, 63);
    rr0.group = 1;
    KeymapZone rr1 = zone_of(s, 0, 127, 62, true, 1, 63);
    rr1.group = 1;
    KeymapZone loud = zone_of(s, 0, 127, 48, true, 64, 127);
    loud.fine_tune_cents = 50.0;
    KeymapZone cached = zone_of(s, 0, 127, 55, false, 64, 127); // a layer that isn't VARISPEED: live here
    const SamplerZone z = keymap_zone({rr0, rr1, loud, cached});
    Pool p(z);
    const int expect[] = {0, 1, 0};
    std::int64_t now = 0;
    for (int i = 0; i < 3; ++i) {
        (void)p.pool.note_on(0, z, false, nullptr, nullptr, nullptr, 67, 0.3f, now);
        const VoiceInfo v = first_voice(p.pool);
        CHECK(v.keymap_zone == expect[i]);
        CHECK(v.varispeed);
        CHECK(v.rate == Approx(std::exp2((67 - (expect[i] == 0 ? 60 : 62)) / 12.0)).epsilon(1e-12));
        CHECK(p.pool.active_voices() == 1);
        p.pool.note_off(0, 67, now + 64);
        (void)render_left(p.pool, now, 256);
        now += 256;
        CHECK(p.pool.active_voices() == 0);
    }
    // The loud layer: the VARISPEED zone plays; the other isn't sounded
    // without a copy or a shifter (not the selected track).
    p.pool.reset();
    CHECK(p.pool.note_on(0, z, false, nullptr, nullptr, nullptr, 67, 1.0f, 0) == KeySource::not_cached);
    const VoiceInfo v = first_voice(p.pool);
    CHECK(v.keymap_zone == 2);
    CHECK(v.rate == Approx(std::exp2((67 - 48 + 0.5) / 12.0)).epsilon(1e-12));
    CHECK(p.pool.active_voices() == 1);
}

TEST_CASE("varispeed: the pitch cache makes no copies of a VARISPEED zone, which takes nothing of the budget",
          "[keymap][varispeed][cache][engine]")
{
    const auto s = pun::test::sine_sample(440.0, rate, 0.1); // 4800 frames, mono
    const std::size_t copy = 4800 * sizeof(float);
    Engine engine(manual_config());
    engine.prepare(rate, 128);
    // Zone 0 VARISPEED (keys 0-63), zone 1 not (64-127).
    publish_keymap(engine, 0, Keymap::make({zone_of(s, 0, 63, 48, true), zone_of(s, 64, 127, 72, false)}));
    PitchCache& cache = engine.pitch_cache(0, SoundSlot::a);
    engine.request_pitch_keys(std::vector<std::uint8_t>{40, 50, 70, 80});
    CHECK_FALSE(cache.keymap_planned(0, 40));
    CHECK_FALSE(cache.keymap_planned(0, 50));
    CHECK(cache.keymap_planned(1, 70));
    CHECK(cache.keymap_planned(1, 80));
    CHECK(engine.keymap_budget().used() == 2 * copy);
    CHECK(cache.render_all() == 2);
    CHECK(cache.stats().cached_keys == 2);

    // A key never requested plays at once, from the sample, and adds nothing.
    REQUIRE(engine.push_command(Command::make_note_on(41, 1.0f)));
    (void)run_left(engine, 256);
    CHECK(engine.voices().info(0, SoundSlot::a).source == KeySource::root);
    CHECK(engine.keys_not_cached() == 0);
    CHECK(cache.pending_keys() == 0);
    CHECK(cache.render_all() == 0);
    CHECK(engine.keymap_budget().used() == 2 * copy);

    // Every zone VARISPEED: nothing planned or rendered for any key.
    std::vector<KeymapZone> zones;
    for (int r = 0; r < 4; ++r) {
        zones.push_back(zone_of(s, 32 * r, 32 * r + 31, 32 * r + 16, true));
    }
    publish_keymap(engine, 1, Keymap::make(zones));
    std::vector<std::uint8_t> every(128);
    for (std::size_t k = 0; k < every.size(); ++k) {
        every[k] = static_cast<std::uint8_t>(k);
    }
    engine.request_pitch_keys(1, every);
    PitchCache& all = engine.pitch_cache(1, SoundSlot::a);
    CHECK(all.keymap_planned_bytes() == 0);
    CHECK(all.pending_keys() == 0);
    CHECK(all.render_all() == 0);
    CHECK(all.stats().cached_keys == 0);
    CHECK(engine.keymap_budget().used() == 2 * copy); // track 1's plan only
}

TEST_CASE("varispeed: GLIDE slides a VARISPEED zone's rate, linear in semitones, the same at every block size",
          "[keymap][varispeed][voice-pool][glide]")
{
    const SamplerZone z = keymap_zone({zone_of(pun::test::sine_sample(440.0, rate, 2.0, 0.5), 0, 127, 69, true)});
    const std::int64_t at = 1000;
    const std::uint32_t len = 4800;
    std::vector<float> reference;
    for (const std::uint32_t block : {1u, 64u, 100u, 512u}) {
        INFO("block " << block);
        Pool p(z);
        REQUIRE(p.pool.note_on(z, nullptr, nullptr, 69, 1.0f, 0) == KeySource::root);
        std::vector<float> l(20000, 0.0f);
        std::vector<float> r(20000, 0.0f);
        std::vector<double> curve;
        for (std::int64_t done = 0; done < 20000;) {
            if (done == at) {
                REQUIRE(p.pool.legato(0, z, nullptr, 69, 81, len, done));
            }
            if (done >= at && (done - at) % 1200 == 0 && done - at <= len) {
                curve.push_back(first_voice(p.pool).glide_semitones);
            }
            std::int64_t n = std::min<std::int64_t>(block, 20000 - done);
            if (done < at) {
                n = std::min(n, at - done);
            }
            p.pool.render(l.data() + done, r.data() + done, static_cast<std::uint32_t>(n), done);
            done += n;
        }
        if (block == 1u || block == 100u) {
            REQUIRE(curve.size() == 5); // -12, -9, -6, -3, 0
            for (std::size_t i = 0; i < 5; ++i) {
                CHECK(curve[i] == Approx(-12.0 + 3.0 * static_cast<double>(i)).margin(1e-9));
            }
        }
        const VoiceInfo v = first_voice(p.pool);
        CHECK(v.note == 81);
        CHECK(v.glide_left == 0);
        CHECK(v.source == KeySource::root);
        CHECK(v.varispeed);
        CHECK(v.shift_semitones == Approx(12.0));
        CHECK(v.rate == Approx(2.0).epsilon(1e-12));
        CHECK(p.pool.active_voices() == 1);
        // Heard: A4 before, about D#5 (75) half-way, A5 after.
        CHECK(semitones_of(frequency(l, 0, 1000)) == Approx(69.0).margin(0.02));
        CHECK(semitones_of(frequency(l, static_cast<std::size_t>(at + len / 2 - 480), 960)) ==
              Approx(75.0).margin(0.05));
        CHECK(semitones_of(frequency(l, static_cast<std::size_t>(at + len + 100), 9000)) == Approx(81.0).margin(0.01));
        if (reference.empty()) {
            reference = l;
        } else {
            CHECK(l == reference); // bit for bit, however the render is split
        }
    }
    // A keymap zone that isn't VARISPEED still plays a fresh note.
    KeymapZone plain = zone_of(pun::test::sine_sample(440.0, rate, 2.0, 0.5), 0, 127, 69, false);
    const SamplerZone y = keymap_zone({plain});
    Pool q(y);
    REQUIRE(q.pool.note_on(y, nullptr, nullptr, 69, 1.0f, 0) == KeySource::root);
    CHECK_FALSE(q.pool.legato(0, y, nullptr, 69, 81, len, 0));
}

TEST_CASE("varispeed: GLIDE through the engine slides every zone of a layered VARISPEED note",
          "[keymap][varispeed][engine][glide]")
{
    // Two velocity-less layers (both zones hold every key), each its own slot.
    const auto s = pun::test::sine_sample(440.0, rate, 2.0, 0.25);
    Engine engine(manual_config());
    engine.set_master_limit_on(false);
    engine.prepare(rate, 128);
    publish_keymap(engine, 0, Keymap::make({zone_of(s, 0, 127, 69, true), zone_of(s, 0, 127, 57, true)}));
    REQUIRE(engine.set_track_midi_fx(0, 0, MidiFxType::glide));
    REQUIRE(engine.set_track_midi_fx_param(0, 0, GlideMidiEffect::time, 50.0f));
    REQUIRE(engine.push_command(Command::make_note_on(69, 1.0f, 0, 0)));
    (void)run_left(engine, 1024);
    CHECK(engine.voices().active_voices() == 2);
    REQUIRE(engine.push_command(Command::make_note_on(76, 1.0f, 0, 0))); // 69 still held: legato
    (void)run_left(engine, 4096); // past the 50 ms slide
    CHECK(engine.voices().active_voices() == 2);
    std::vector<double> rates;
    for (std::size_t i = 0; i < engine.voices().voice_count(); ++i) {
        const VoiceInfo v = engine.voices().info(i, SoundSlot::a);
        if (v.stage != AmpEnvelope::Stage::idle) {
            CHECK(v.note == 76);
            CHECK(v.glide_left == 0);
            rates.push_back(v.rate);
        }
    }
    std::sort(rates.begin(), rates.end());
    REQUIRE(rates.size() == 2);
    CHECK(rates[0] == Approx(std::exp2(7.0 / 12.0)).epsilon(1e-12));  // from 69
    CHECK(rates[1] == Approx(std::exp2(19.0 / 12.0)).epsilon(1e-12)); // from 57
    CHECK(engine.pitch_cache(0, SoundSlot::a).render_all() == 0);
}

TEST_CASE("varispeed: the flag round-trips through the engine's set state", "[keymap][varispeed][sets]")
{
    KeymapZone on = zone_of(pun::test::dc_sample(0.5f, 4800), 0, 63, 60, true);
    on.loop.on = true;
    KeymapZone off = zone_of(pun::test::dc_sample(0.25f, 4800), 64, 127, 72, false);
    SetState state;
    state.tracks.resize(1);
    state.tracks[0].a.keymap = {on, off};
    clamp_set_state(state);
    REQUIRE(state.tracks[0].a.keymap.size() == 2);
    CHECK(state.tracks[0].a.keymap[0].varispeed);
    CHECK_FALSE(state.tracks[0].a.keymap[1].varispeed);

    Engine engine(manual_config());
    engine.prepare(rate, 128);
    REQUIRE(engine.restore_set(state));
    const SetState captured = engine.capture_set();
    REQUIRE(!captured.tracks.empty());
    CHECK(captured.tracks[0] == state.tracks[0]);
    CHECK(captured.tracks[0].a.keymap[0].varispeed);
    CHECK_FALSE(captured.tracks[0].a.keymap[1].varispeed);
    // The flag is part of the sound: a set that differs only there differs.
    SetState flipped = state;
    flipped.tracks[0].a.keymap[1].varispeed = true;
    CHECK_FALSE(flipped.tracks[0] == state.tracks[0]);
    const std::uint64_t revision = engine.set_revision();
    REQUIRE(engine.restore_set(flipped));
    CHECK(engine.set_revision() != revision);
    CHECK(engine.capture_set().tracks[0].a.keymap[1].varispeed);
}

TEST_CASE("varispeed: VARISPEED keymaps, their glides, round robins and PANIC don't allocate or lock",
          "[keymap][varispeed][engine][realtime][rt-guard]")
{
    if constexpr (audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        EngineConfig config = manual_config();
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        engine.prepare(rate, 128);
        for (std::size_t t = 0; t < engine.track_count(); ++t) {
            std::vector<KeymapZone> zones;
            for (int k = 0; k < 12; ++k) {
                KeymapZone z = zone_of(pun::test::sine_sample(200.0 + 37.0 * k, rate, 0.2, 0.2), 36 + 4 * (k % 6),
                                       39 + 4 * (k % 6), 37 + 4 * (k % 6), k != 5, k < 6 ? 1 : 64, k < 6 ? 63 : 127);
                z.group = k % 3 == 0 ? 1u : 0u;
                z.pan = (k % 5 - 2) * 0.4;
                z.loop.on = k % 4 == 1;
                z.fine_tune_cents = (k % 3 - 1) * 20.0;
                zones.push_back(z);
            }
            auto s = std::make_unique<ProjectSnapshot>();
            s->zone.keymap = Keymap::make(zones);
            s->zone.resampler = t % 2 == 0 ? ResamplerKind::sinc : ResamplerKind::linear;
            s->zone.amp.release_seconds = 0.01;
            s->zone.direction = t % 4 == 3 ? PlayDirection::ping_pong : PlayDirection::forward;
            if (t % 3 == 1) {
                s->zone.b.keymap = s->zone.keymap;
                s->zone.b_offset_semitones = 5;
                s->zone.filter.type = FilterType::low_pass;
            }
            if (t % 3 == 2) {
                s->zone.fm.ratio = 2.0; // FM moves the reads
            }
            engine.publish(t, std::move(s));
            if (t % 2 == 0) {
                REQUIRE(engine.set_track_midi_fx(t, 0, MidiFxType::glide));
                REQUIRE(engine.set_track_midi_fx_param(t, 0, GlideMidiEffect::time, 20.0f));
            }
        }
        std::vector<float> l(128);
        std::vector<float> r(128);
        float* outputs[] = {l.data(), r.data()};
        for (int round = 0; round < 40; ++round) {
            for (std::size_t t = 0; t < engine.track_count(); ++t) {
                const auto t8 = static_cast<std::uint8_t>(t);
                const auto k = static_cast<std::uint32_t>(round * 7 + static_cast<int>(t) * 3);
                const auto key = static_cast<std::uint8_t>(34 + k % 30);
                const auto next = static_cast<std::uint8_t>(34 + (k + 5) % 30);
                // Overlapping notes: a legato on the GLIDE tracks.
                REQUIRE(engine.push_command(Command::make_note_on(key, (k % 2 == 0) ? 0.3f : 0.9f, k % 100, t8)));
                REQUIRE(engine.push_command(Command::make_note_on(next, 0.6f, 100 + k % 100, t8)));
                REQUIRE(engine.push_command(Command::make_note_off(key, 300, t8)));
                REQUIRE(engine.push_command(Command::make_note_off(next, 400, t8)));
            }
            if (round == 10) {
                REQUIRE(engine.push_command(Command::make_transport(TransportAction::start)));
            }
            if (round == 30) {
                REQUIRE(engine.panic());
            }
            for (int b = 0; b < 4; ++b) {
                engine.render(outputs, 2, 128);
                Event e{};
                while (engine.pop_event(e)) {
                }
            }
        }
        CHECK(log.total() == 0);
        CHECK(engine.dropped_events() == 0);
    } else {
        SUCCEED("guard compiled out in release builds");
    }
}
