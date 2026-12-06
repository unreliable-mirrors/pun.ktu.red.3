// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Oscillator sounds (issue #168, ADR 0191): a sound (A or B) can be SINE,
// TRIANGLE, SAW, SQUARE or NOISE instead of a sample. Pitch per wave across
// the octaves (A4 = 440 Hz, so C3 = MIDI 60 = 261.63 Hz), OCT and cents;
// SAW and SQUARE band-limited at high notes; every wave at SINE's RMS
// (-6 dBFS peak); NOISE seeded, so renders and exports repeat; A = OSC with
// B = a sample; the envelopes and the filter apply; OCT and cents as
// modulation targets; the set's round trip; the audio-thread guard.

#include "support/offline_render.hpp"
#include "support/realtime_stress.hpp"
#include "support/signal_analysis.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/clip.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/export_render.hpp>
#include <pun/engine/mod_matrix.hpp>
#include <pun/engine/mod_params.hpp>
#include <pun/engine/oscillator.hpp>
#include <pun/engine/scene.hpp>
#include <pun/engine/set_state.hpp>
#include <pun/engine/voice_pool.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <numbers>
#include <span>
#include <vector>

using Catch::Approx;
using namespace pun::engine;
using pun::test::AudioBuffer;
using pun::test::BlockSizes;
using pun::test::OfflineRenderOptions;

namespace {

constexpr double rate = 48000.0;
constexpr OscWave pitched[] = {OscWave::sine, OscWave::triangle, OscWave::saw, OscWave::square};
constexpr OscWave every_wave[] = {OscWave::sine, OscWave::triangle, OscWave::saw, OscWave::square, OscWave::noise};

OscSettings osc(OscWave wave, int oct = 0, double cents = 0.0, bool free = false)
{
    OscSettings o;
    o.wave = wave;
    o.oct = oct;
    o.cents = cents;
    o.free = free;
    return o;
}

SamplerZone osc_zone(const OscSettings& o)
{
    SamplerZone z;
    z.osc = o;
    z.amp = pun::test::instant_envelope();
    return z;
}

// `frames` of channel 0 of one held note on a voice pool (no engine).
std::vector<float> pool_note(const SamplerZone& zone, std::uint8_t note, std::size_t frames, std::uint32_t block = 256)
{
    VoicePool pool(4, 2, 0);
    pool.prepare(rate);
    REQUIRE(pool.note_on(zone, nullptr, nullptr, note, 1.0f, 0) == KeySource::osc);
    std::vector<float> l(frames, 0.0f);
    std::vector<float> r(frames, 0.0f);
    for (std::size_t done = 0; done < frames;) {
        const auto n = static_cast<std::uint32_t>(std::min<std::size_t>(block, frames - done));
        pool.set_osc(zone);
        pool.render(l.data() + done, r.data() + done, n, static_cast<std::int64_t>(done));
        done += n;
    }
    CHECK(l == r); // mono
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

std::unique_ptr<ProjectSnapshot> snapshot_of(const SamplerZone& z)
{
    auto s = std::make_unique<ProjectSnapshot>();
    s->zone = z;
    return s;
}

// An engine (MAIN without the limiter) playing `zone` on track 0: a note
// on at 0, a note off at `off` (< 0: held).
AudioBuffer engine_note(const SamplerZone& zone, std::uint8_t note, std::int64_t frames, std::int64_t off = -1,
                        BlockSizes blocks = BlockSizes::fixed(128), float velocity = 1.0f)
{
    Engine engine(manual_config());
    engine.set_master_limit_on(false);
    engine.prepare(rate, 512);
    engine.publish(0, snapshot_of(zone));
    OfflineRenderOptions o;
    o.blocks = std::move(blocks);
    o.script.push_back({0, Command::make_note_on(note, velocity)});
    if (off >= 0) {
        o.script.push_back({off, Command::make_note_off(note)});
    }
    return pun::test::render_offline(engine, frames, o);
}

std::span<const float> part(const std::vector<float>& v, std::size_t from, std::size_t n)
{
    return std::span<const float>(v).subspan(from, n);
}

// The 4-term Blackman-Harris window (-92 dB side lobes) on `v`, then its
// amplitude spectrum (v.size() a power of two).
std::vector<double> windowed_spectrum(std::vector<float> v)
{
    const double n = static_cast<double>(v.size());
    for (std::size_t i = 0; i < v.size(); ++i) {
        const double x = 2.0 * std::numbers::pi * static_cast<double>(i) / n;
        const double w = 0.35875 - 0.48829 * std::cos(x) + 0.14128 * std::cos(2.0 * x) - 0.01168 * std::cos(3.0 * x);
        v[i] = static_cast<float>(v[i] * w);
    }
    return pun::test::amplitude_spectrum(v);
}

struct Aliasing {
    double fundamental = 0.0; // amplitude
    double worst_alias = 0.0; // the strongest bin away from every harmonic, re the fundamental (dB)
};

// The strongest spectral component that isn't a harmonic of f0 (more than
// `guard` Hz from every k f0 below Nyquist).
Aliasing aliasing(const std::vector<float>& v, double f0)
{
    const std::vector<double> s = windowed_spectrum(v);
    const double bin = rate / static_cast<double>(v.size());
    const double guard = 60.0;
    Aliasing a;
    a.fundamental = s[static_cast<std::size_t>(std::lround(f0 / bin))];
    double worst = 0.0;
    for (std::size_t b = static_cast<std::size_t>(std::ceil(20.0 / bin)); b < s.size(); ++b) {
        const double f = static_cast<double>(b) * bin;
        const double k = std::round(f / f0);
        if (k >= 1.0 && std::abs(f - k * f0) < guard) {
            continue; // a harmonic
        }
        worst = std::max(worst, s[b]);
    }
    a.worst_alias = 20.0 * std::log10(std::max(worst, 1e-12) / a.fundamental);
    return a;
}

} // namespace

TEST_CASE("osc: the tuning is A4 = 440 Hz, C3 = MIDI 60 = 261.63 Hz, OCT and cents shift it", "[osc]")
{
    CHECK(osc_frequency(69.0) == 440.0);
    CHECK(osc_frequency(60.0) == Approx(261.6255653).epsilon(1e-9));
    CHECK(osc_semitones(osc(OscWave::saw, -2, 50.0)) == -23.5);
    OscSettings wild = osc(static_cast<OscWave>(9), 7, std::nan(""));
    clamp_osc(wild);
    CHECK(wild == osc(OscWave::none, 3, 0.0));
    OscSettings far = osc(OscWave::sine, -9, -400.0);
    clamp_osc(far);
    CHECK(far == osc(OscWave::sine, -3, -100.0));
}

TEST_CASE("osc: every pitched wave plays the note's own pitch at every octave, and the cents", "[osc]")
{
    for (const OscWave wave : pitched) {
        for (int oct = OscSettings::min_oct; oct <= OscSettings::max_oct; ++oct) {
            for (const double cents : {0.0, 37.0}) {
                const std::vector<float> v = pool_note(osc_zone(osc(wave, oct, cents)), 60, 24000);
                const double expected = pun::test::middle_c_hz * std::exp2(oct + cents / 1200.0);
                const double measured =
                    pun::test::peak_frequency(part(v, 4800, 16384), rate, expected * 0.97, expected * 1.03);
                INFO("wave " << static_cast<int>(wave) << " oct " << oct << " cents " << cents);
                CHECK(std::abs(pun::test::cents_between(measured, expected)) < 0.5);
            }
        }
        // Across the keyboard: A4 and A1 by zero crossings too.
        for (const std::uint8_t note : {std::uint8_t{33}, std::uint8_t{69}, std::uint8_t{93}}) {
            const std::vector<float> v = pool_note(osc_zone(osc(wave)), note, 48000);
            const double expected = pun::test::note_frequency(note);
            const double measured = pun::test::estimate_frequency(part(v, 0, 48000), rate);
            INFO("wave " << static_cast<int>(wave) << " note " << static_cast<int>(note));
            CHECK(std::abs(pun::test::cents_between(measured, expected)) < 1.0);
        }
    }
}

TEST_CASE("osc: SAW and SQUARE are band-limited, high notes don't alias", "[osc]")
{
    // A ~4 kHz fundamental (B7, 3951 Hz) at 48 kHz: a naive saw's harmonics 7
    // and up fold back between the true ones (12.15 samples a period: no fold
    // lands on a harmonic). The band-limited steps keep every fold far below.
    SamplerZone z = osc_zone(osc(OscWave::saw));
    const double f0 = pun::test::note_frequency(107);
    const std::uint8_t key = 107;
    for (const OscWave wave : {OscWave::saw, OscWave::square}) {
        z.osc = osc(wave);
        const std::vector<float> v = pool_note(z, key, 4800 + 65536);
        const Aliasing a = aliasing(std::vector<float>(v.begin() + 4800, v.end()), f0);
        INFO("wave " << static_cast<int>(wave) << ": worst alias " << a.worst_alias << " dB");
        CHECK(a.fundamental > 0.05); // x the window's gain
        CHECK(a.worst_alias < -80.0);
    }
    // The same wave without the correction, for scale: the steps take the
    // naive saw's folds down by tens of dB.
    std::vector<float> naive(65536);
    double phase = 0.0;
    for (float& x : naive) {
        x = static_cast<float>(2.0 * phase - 1.0);
        phase += f0 / rate;
        phase -= phase >= 1.0 ? 1.0 : 0.0;
    }
    CHECK(aliasing(naive, f0).worst_alias > -40.0);
}

TEST_CASE("osc: every wave has SINE's loudness, SINE peaks at -6 dBFS", "[osc]")
{
    const double target = 0.5 / std::numbers::sqrt2;
    for (const OscWave wave : every_wave) {
        const std::vector<float> v = pool_note(osc_zone(osc(wave)), 57, 48000); // A3, 220 Hz
        const double rms = pun::test::rms(part(v, 0, 48000));
        INFO("wave " << static_cast<int>(wave) << ": RMS " << 20.0 * std::log10(rms) << " dBFS");
        CHECK(20.0 * std::log10(rms / target) == Approx(0.0).margin(0.1));
        if (wave == OscWave::sine) {
            CHECK(pun::test::peak(part(v, 0, 48000)) == Approx(0.5).epsilon(1e-4));
        }
        CHECK(pun::test::peak(part(v, 0, 48000)) < 0.75); // no overshoot to speak of
    }
    // TRIANGLE has no DC: its mean over whole cycles (11 at 220 Hz) is ~0
    // from the first one.
    const std::vector<float> t = pool_note(osc_zone(osc(OscWave::triangle)), 57, 2400);
    double mean = 0.0;
    for (std::size_t i = 0; i < 2400; ++i) {
        mean += t[i];
    }
    CHECK(std::abs(mean / 2400.0) < 1e-3);
}

TEST_CASE("osc: a render doesn't depend on how it is split; NOISE repeats from the same set", "[osc]")
{
    for (const OscWave wave : every_wave) {
        for (const bool free : {false, true}) {
            SamplerZone z = osc_zone(osc(wave, 1, -12.0, free));
            z.amp.release_seconds = 0.05;
            const AudioBuffer a = engine_note(z, 64, 12000, 7000);
            const AudioBuffer b = engine_note(z, 64, 12000, 7000, BlockSizes::random(1, 512, 5));
            INFO("wave " << static_cast<int>(wave) << " free " << free);
            CHECK(a == b);
            CHECK(pun::test::rms(std::span<const float>(a.channels[0]).subspan(0, 7000)) > 0.2);
        }
    }
    // NOISE: other notes, other noise; a repeat, the same.
    const AudioBuffer n60 = engine_note(osc_zone(osc(OscWave::noise)), 60, 4800);
    const AudioBuffer n61 = engine_note(osc_zone(osc(OscWave::noise)), 61, 4800);
    CHECK(n60 == engine_note(osc_zone(osc(OscWave::noise)), 60, 4800));
    CHECK_FALSE(n60 == n61);
}

TEST_CASE("osc: phase 0 starts every note alike; FREE carries the wave on", "[osc]")
{
    SamplerZone z = osc_zone(osc(OscWave::sine));
    VoicePool pool(4, 2, 0);
    pool.prepare(rate);
    std::vector<float> l(1000, 0.0f);
    std::vector<float> r(1000, 0.0f);
    pool.set_osc(z);
    REQUIRE(pool.note_on(z, nullptr, nullptr, 69, 1.0f, 777) == KeySource::osc);
    CHECK(pool.info(0).position == 0.0);
    pool.reset();
    z.osc.free = true;
    REQUIRE(pool.note_on(z, nullptr, nullptr, 69, 1.0f, 777) == KeySource::osc);
    const double expected = std::fmod(440.0 / rate * 777.0, 1.0);
    CHECK(pool.info(0).position == Approx(expected).margin(1e-9));
    CHECK(pool.info(0).source == KeySource::osc);
    CHECK(pool.info(0).sample == nullptr);
}

TEST_CASE("osc: A as an oscillator with B a sample, at the balance", "[osc][ab]")
{
    // A a SINE at the key, B a 660 Hz sample rooted at A4: note 69 plays
    // 440 Hz from A and 660 Hz from B, both -3 dB at balance 0.5.
    SamplerZone z = osc_zone(osc(OscWave::sine));
    z.b.sample = pun::test::sine_sample(660.0, rate, 1.0, 0.5f);
    z.b.root_key = 69;
    z.balance = 0.5f;
    const AudioBuffer both = engine_note(z, 69, 24000);
    const std::span<const float> w = std::span<const float>(both.channels[0]).subspan(4800, 16384);
    const double a = pun::test::dft_magnitude(w, rate, 440.0);
    const double b = pun::test::dft_magnitude(w, rate, 660.0);
    CHECK(a > 0.02);
    CHECK(a == Approx(b).epsilon(0.02)); // the same peak (0.5) on both sides
    // Balance 0: A alone; 1: B alone.
    z.balance = 0.0f;
    const AudioBuffer only_a = engine_note(z, 69, 24000);
    CHECK(pun::test::dft_magnitude(std::span<const float>(only_a.channels[0]).subspan(4800, 16384), rate, 660.0) < 1e-4);
    z.balance = 1.0f;
    const AudioBuffer only_b = engine_note(z, 69, 24000);
    CHECK(pun::test::dft_magnitude(std::span<const float>(only_b.channels[0]).subspan(4800, 16384), rate, 440.0) < 1e-4);
    // B an oscillator too, at its offset: a fifth up, no cache, no root.
    z.b = SamplerSound{};
    z.b.osc = osc(OscWave::sine, 0, 0.0);
    z.b_offset_semitones = 7;
    z.balance = 0.5f;
    VoicePool pool(4, 2, 0);
    pool.prepare(rate);
    pool.note_on(z, nullptr, nullptr, 69, 1.0f, 0);
    CHECK(pool.last_b_source() == KeySource::osc);
    CHECK(pool.last_b_note() == 76);
}

TEST_CASE("osc: the amp envelope, the filter and its envelope apply", "[osc]")
{
    SamplerZone z = osc_zone(osc(OscWave::saw));
    z.amp.attack_seconds = 0.02;
    z.amp.release_seconds = 0.02;
    const AudioBuffer env = engine_note(z, 48, 9600, 4800);
    const auto& c = env.channels[0];
    CHECK(pun::test::peak(std::span<const float>(c).subspan(0, 48)) < 0.05);     // the attack's first ms
    CHECK(pun::test::peak(std::span<const float>(c).subspan(1920, 960)) > 0.55); // sustained
    CHECK(pun::test::all_zero(std::span<const float>(c).subspan(4800 + 1100, 9600 - 5900))); // released and gone

    // A low-pass at 500 Hz takes the saw's 10th harmonic (1308 Hz) down;
    // the filter envelope opening it brings it back.
    SamplerZone open = osc_zone(osc(OscWave::saw));
    SamplerZone closed = open;
    closed.filter.type = FilterType::low_pass;
    closed.filter.cutoff_hz = 500.0;
    closed.filter.resonance = 0.0f;
    const auto tenth = [](const AudioBuffer& b) {
        return pun::test::dft_magnitude(std::span<const float>(b.channels[0]).subspan(4800, 16384), rate,
                                        10.0 * pun::test::note_frequency(48));
    };
    const double open_10 = tenth(engine_note(open, 48, 24000));
    const double closed_10 = tenth(engine_note(closed, 48, 24000));
    CHECK(20.0 * std::log10(closed_10 / open_10) < -12.0);
    SamplerZone swept = closed;
    swept.filter.env_octaves = 4.0;
    swept.filter.envelope = {0.0, 0.0, 1.0f, 0.1}; // fully open at once: +4 octaves (8 kHz)
    const double swept_10 = tenth(engine_note(swept, 48, 24000));
    CHECK(swept_10 > closed_10 * 4.0);
}

TEST_CASE("osc: an oscillator is never cached or analysed, and the tape applies", "[osc]")
{
    Engine engine(manual_config());
    engine.set_master_limit_on(false); // no lookahead: the tape's end where it is
    engine.prepare(rate, 256);
    SamplerZone z = osc_zone(osc(OscWave::square, -1));
    z.sample = pun::test::a440_sample(); // ignored: the oscillator wins
    z.tape.on = true;
    z.tape.length_seconds = 0.05;
    engine.publish(0, snapshot_of(z));
    CHECK(engine.pitch_cache(0, SoundSlot::a).pending_keys() == 0);
    CHECK(engine.capture_set().tracks.at(0).a.audio == nullptr);
    OfflineRenderOptions o;
    o.script.push_back({0, Command::make_note_on(60, 1.0f)});
    const AudioBuffer b = pun::test::render_offline(engine, 9600, o);
    const auto& c = b.channels[0];
    CHECK(pun::test::rms(std::span<const float>(c).subspan(0, 2000)) > 0.2);
    CHECK(pun::test::all_zero(std::span<const float>(c).subspan(2400, 7200))); // the tape ran out at 50 ms
    CHECK(engine.keys_not_cached() == 0);
}

TEST_CASE("osc: OCT and cents are modulation targets of A and B", "[osc][modulation]")
{
    CHECK(sound_address(0, SoundParam::a_oct).slot == sound_slot_a);
    CHECK(sound_address(0, SoundParam::a_cents).slot == sound_slot_a);
    CHECK(sound_address(0, SoundParam::b_oct).slot == sound_slot_b);
    CHECK(sound_address(0, SoundParam::b_cents).slot == sound_slot_b);
    CHECK(mod_from_unit(sound_param_spec(SoundParam::a_cents), 0.75f) == Approx(50.0f));
    CHECK(mod_from_unit(sound_param_spec(SoundParam::b_oct), 1.0f) == 3.0f);

    const auto play = [](SoundParam p, float to, std::uint8_t note) {
        Engine engine(manual_config());
        engine.set_master_limit_on(false);
        engine.prepare(rate, 512);
        SamplerZone z = osc_zone(osc(OscWave::sine));
        z.b.osc = osc(OscWave::sine);
        z.balance = p == SoundParam::b_oct || p == SoundParam::b_cents ? 1.0f : 0.0f;
        engine.publish(0, snapshot_of(z));
        ModulatorSettings m = default_modulator_settings(ModType::macro);
        m.values[static_cast<std::size_t>(MacroSetting::value)] = 1.0f;
        m.values[static_cast<std::size_t>(MacroSetting::smoothing_ms)] = 0.0f;
        REQUIRE(engine.set_modulator(0, m) == ModResult::ok);
        ModAssignment a;
        a.modulator = 0;
        a.target = sound_address(0, p);
        a.from = 0.0f;
        a.to = to;
        REQUIRE(engine.assign_modulation(a) == ModResult::ok);
        OfflineRenderOptions o;
        o.script.push_back({0, Command::make_note_on(note, 1.0f)});
        const AudioBuffer b = pun::test::render_offline(engine, 24000, o);
        return pun::test::peak_frequency(std::span<const float>(b.channels[0]).subspan(4800, 16384), rate, 100.0,
                                         2000.0);
    };
    // +0.25 of the range: cents +50; OCT +1.5 rounds to +2 octaves.
    CHECK(std::abs(pun::test::cents_between(play(SoundParam::a_cents, 0.25f, 69), 440.0 * std::exp2(50.0 / 1200.0))) <
          0.5);
    CHECK(std::abs(pun::test::cents_between(play(SoundParam::a_oct, 0.25f, 57), 880.0)) < 0.5);
    CHECK(std::abs(pun::test::cents_between(play(SoundParam::b_cents, -0.25f, 69), 440.0 * std::exp2(-50.0 / 1200.0))) <
          0.5);
    CHECK(std::abs(pun::test::cents_between(play(SoundParam::b_oct, -1.0f / 6.0f, 69), 220.0)) < 0.5);
}

TEST_CASE("osc: a set holds the oscillators and opens them again", "[osc][sets]")
{
    Engine engine(manual_config());
    engine.prepare(rate, 256);
    SamplerZone z = osc_zone(osc(OscWave::triangle, -2, 12.5, true));
    z.b.osc = osc(OscWave::noise);
    engine.publish(0, snapshot_of(z));
    const SetState set = engine.capture_set();
    REQUIRE(set.tracks.size() == 1);
    CHECK(set.tracks[0].a.osc == osc(OscWave::triangle, -2, 12.5, true));
    CHECK(set.tracks[0].b.osc == osc(OscWave::noise));
    CHECK(set.tracks[0].a.audio == nullptr);
    CHECK_FALSE(set.tracks[0].empty());

    Engine other(manual_config());
    other.prepare(rate, 256);
    other.restore_set(set);
    CHECK(other.capture_set() == set);

    // A sound with both: the oscillator is kept, the sample fields dropped.
    SetState both = set;
    both.tracks[0].a.audio = pun::test::a440_sample();
    both.tracks[0].a.shaped = true;
    both.tracks[0].a.root_key = 50;
    clamp_set_state(both);
    CHECK(both.tracks[0].a.audio == nullptr);
    CHECK(both.tracks[0].a.root_key == 60);
    CHECK(both.tracks[0].a.osc.wave == OscWave::triangle);
}

TEST_CASE("osc: an export with oscillators renders bit for bit the same", "[osc][export]")
{
    Engine engine(manual_config());
    engine.prepare(rate, 256);
    SamplerZone z = osc_zone(osc(OscWave::noise));
    z.b.osc = osc(OscWave::saw, -1, 0.0, true);
    z.amp.release_seconds = 0.05;
    engine.publish(0, snapshot_of(z));
    ClipContents c;
    c.beats = 4;
    for (ClipTick s = 0; s < 3840; s += 480) {
        ClipNote n;
        n.pitch = static_cast<std::uint8_t>(48 + s / 480);
        n.start = s;
        n.length = 240;
        n.velocity = 100;
        c.notes.push_back(n);
    }
    const ClipId clip = engine.clip_store().create(c);
    SceneContents sc;
    sc.slots = {clip};
    const SceneId scene = engine.create_scene(sc);
    REQUIRE(engine.append_chain_step(scene, 0, 2));
    SetState set = engine.capture_set();
    set.transport.tempo_bpm = 240.0;

    ExportSettings s;
    s.range = ExportRange::song();
    s.tail = ExportTail::fixed(0.1);
    s.sample_rate = rate;
    s.pitch_range_semitones = 0;
    struct Sink final : ExportSink {
        bool begin(const ExportStart&) override { return true; }
        bool write(const ExportBlock& b) override
        {
            left.insert(left.end(), b.master.left, b.master.left + b.frames);
            right.insert(right.end(), b.master.right, b.master.right + b.frames);
            return true;
        }
        std::vector<float> left;
        std::vector<float> right;
    };
    Sink first;
    Sink second;
    ExportRender x(set, s);
    REQUIRE(x.run(first).status == ExportStatus::done);
    ExportRender y(set, s);
    REQUIRE(y.run(second).status == ExportStatus::done);
    REQUIRE(first.left.size() == second.left.size());
    CHECK(first.left == second.left);
    CHECK(first.right == second.right);
    CHECK(pun::test::peak(first.left) > 0.1);
}

TEST_CASE("osc: oscillators, their changes and modulation run under the audio-thread guard",
          "[osc][realtime][rt-guard]")
{
    pun::test::ViolationLog log;
    {
        EngineConfig config = manual_config();
        config.voices = 6; // steals
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        config.housekeeping_period = std::chrono::milliseconds{1};
        Engine engine(config);
        engine.prepare(rate, 256);
        ModulatorSettings lfo = default_modulator_settings(ModType::lfo);
        REQUIRE(engine.set_modulator(0, lfo) == ModResult::ok);
        ModAssignment vibrato;
        vibrato.modulator = 0;
        vibrato.target = sound_address(0, SoundParam::a_cents);
        vibrato.from = -0.1f;
        vibrato.to = 0.1f;
        REQUIRE(engine.assign_modulation(vibrato) == ModResult::ok);
        vibrato.target = sound_address(0, SoundParam::b_oct);
        REQUIRE(engine.assign_modulation(vibrato) == ModResult::ok);
        std::vector<float> left(256);
        std::vector<float> right(256);
        float* channels[] = {left.data(), right.data()};
        BlockSizes blocks = BlockSizes::random(1, 256, 23);
        for (int i = 0; i < 1500; ++i) {
            if (i % 7 == 0) {
                SamplerZone z = osc_zone(osc(every_wave[i % 5], i % 7 - 3, 10.0 * (i % 11) - 50.0, i % 2 == 0));
                z.b.osc = osc(every_wave[(i / 7) % 5]);
                if (i % 21 == 0) {
                    z.b = SamplerSound{};
                    z.b.sample = pun::test::a440_sample();
                    z.b.root_key = 69;
                }
                z.amp.release_seconds = 0.01 * (i % 4);
                z.filter.type = (i / 30) % 2 == 0 ? FilterType::off : FilterType::low_pass;
                z.tape.on = i % 3 == 0;
                z.tape.length_seconds = 0.1;
                engine.publish(0, snapshot_of(z));
            }
            if (i % 4 == 0) {
                (void)engine.push_command(Command::make_note_on(static_cast<std::uint8_t>(40 + i % 50),
                                                                0.3f + 0.1f * static_cast<float>(i % 7),
                                                                static_cast<std::uint32_t>(i % 100)));
            }
            if (i % 9 == 0) {
                (void)engine.push_command(Command::make_note_off(static_cast<std::uint8_t>(40 + (i - 8) % 50), 0));
            }
            if (i % 401 == 0) {
                (void)engine.panic();
            }
            engine.render(channels, 2, blocks.next());
            Event e{};
            while (engine.pop_event(e)) {
            }
            for (const float x : left) {
                REQUIRE(std::isfinite(x));
            }
        }
        CHECK(engine.voices().steals() > 0);
    }
    CHECK(log.total() == 0);
}
