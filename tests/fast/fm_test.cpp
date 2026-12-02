// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// FM on any sound (issue #170, ADR 0192): each zone's FM operator, a sine
// per note at RATIO x the note's frequency, phase-modulates the sound by
// AMOUNT x its envelope x VEL. On a SINE oscillator that is classic 2-op FM:
// the spectrum is the carrier and sidebands at carrier +- n x modulator with
// Bessel-function levels. On a sample, the read moves by the same index x
// one period / 2 pi. FEEDBACK turns the operator from a sine towards a saw.
// AMOUNT 0 renders exactly as before FM.

#include "support/offline_render.hpp"
#include "support/platform_hash.hpp"
#include "support/realtime_stress.hpp"
#include "support/signal_analysis.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/fm.hpp>
#include <pun/engine/mod_matrix.hpp>
#include <pun/engine/mod_params.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <numbers>
#include <span>
#include <vector>

using Catch::Approx;
using pun::engine::AmpEnvelopeSettings;
using pun::engine::Command;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::FilterType;
using pun::engine::FmSettings;
using pun::engine::OscWave;
using pun::engine::ProjectSnapshot;
using pun::test::AudioBuffer;
using pun::test::BlockSizes;
using pun::test::OfflineRenderOptions;
using pun::test::Script;

namespace {

constexpr double rate = 48000.0;

AmpEnvelopeSettings adsr(double a, double d, float s, double r)
{
    AmpEnvelopeSettings e;
    e.attack_seconds = a;
    e.decay_seconds = d;
    e.sustain_level = s;
    e.release_seconds = r;
    return e;
}

EngineConfig manual_config()
{
    EngineConfig config = pun::test::manual_pitch_cache({}, 2);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    return config;
}

std::uint64_t fnv1a(const AudioBuffer& b)
{
    std::uint64_t h = 1469598103934665603ull;
    for (const auto& c : b.channels) {
        for (const float f : c) {
            std::uint32_t bits = 0;
            std::memcpy(&bits, &f, 4);
            for (int i = 0; i < 4; ++i) {
                h ^= (bits >> (8 * i)) & 0xFFu;
                h *= 1099511628211ull;
            }
        }
    }
    return h;
}

AudioBuffer play(Engine& engine, std::int64_t frames, Script script = {}, BlockSizes blocks = BlockSizes::fixed(128))
{
    OfflineRenderOptions o;
    o.blocks = std::move(blocks);
    o.script = std::move(script);
    return pun::test::render_offline(engine, frames, o);
}

std::shared_ptr<const pun::engine::Sample> stereo_sample()
{
    const auto frames = static_cast<std::size_t>(rate * 1.0);
    const std::vector<float> l = pun::test::sine_wave(440.0, rate, frames, 0.4);
    const std::vector<float> r = pun::test::sine_wave(880.0, rate, frames, 0.3);
    return pun::engine::Sample::make_stereo(rate, l, r);
}

// Scenes rendered before FM (origin/main e2178c1), for "AMOUNT 0 renders as
// before". 0: samples (A stereo, B mono; root, cached and live notes, LP
// filter); 1: oscillators (SAW / SQUARE, then TRIANGLE / SINE, B offset);
// 2: modulated (a MACRO on the cutoff, the attack and the balance).
AudioBuffer before_scene(int scene)
{
    Engine engine(manual_config());
    engine.set_master_limit_on(false); // bit-exact MAIN
    engine.prepare(rate, 512);
    auto s = pun::test::sampler_snapshot(stereo_sample(), 69, adsr(0.004, 0.05, 0.6f, 0.03));
    s->zone.b.sample = pun::test::sine_sample(660.0, rate, 0.6, 0.3);
    s->zone.b.root_key = 69;
    s->zone.balance = 0.4f;
    s->zone.filter.type = FilterType::low_pass;
    s->zone.filter.cutoff_hz = 900.0;
    s->zone.filter.resonance = 0.4f;
    s->zone.filter.env_octaves = 2.0;
    if (scene == 1) {
        s->zone.sample = nullptr;
        s->zone.b.sample = nullptr;
        s->zone.osc.wave = OscWave::saw;
        s->zone.b.osc.wave = OscWave::square;
        s->zone.b.osc.oct = -1;
        s->zone.b_offset_semitones = 7;
        s->zone.filter.type = FilterType::off;
    }
    const ProjectSnapshot zone = *s;
    engine.publish(std::move(s));
    if (scene == 0) {
        pun::test::fill_pitch_cache(engine, {71});
        (void)play(engine, 128);
    }
    if (scene == 2) {
        pun::engine::ModulatorSettings m = pun::engine::default_modulator_settings(pun::engine::ModType::macro);
        m.values[static_cast<std::size_t>(pun::engine::MacroSetting::value)] = 0.7f;
        m.values[static_cast<std::size_t>(pun::engine::MacroSetting::smoothing_ms)] = 20.0f;
        REQUIRE(engine.set_modulator(0, m) == pun::engine::ModResult::ok);
        for (const auto p : {pun::engine::SoundParam::cutoff, pun::engine::SoundParam::attack,
                             pun::engine::SoundParam::balance}) {
            pun::engine::ModAssignment a;
            a.modulator = 0;
            a.target = pun::engine::sound_address(0, p);
            a.from = 0.0f;
            a.to = 0.3f;
            REQUIRE(engine.assign_modulation(a) == pun::engine::ModResult::ok);
        }
    }
    const std::int64_t t = scene == 0 ? 128 : 0;
    AudioBuffer out = play(engine, 24000,
                           {{t, Command::make_note_on(69, 1.0f)},
                            {t + 1700, Command::make_note_on(71, 0.7f)},
                            {t + 3100, Command::make_note_on(74, 0.9f)},
                            {t + 9000, Command::make_note_off(69)},
                            {t + 12000, Command::make_note_off(71)},
                            {t + 16000, Command::make_note_off(74)}},
                           BlockSizes::random(1, 512, 5));
    if (scene == 1) { // the other two waves
        ProjectSnapshot other = zone;
        other.zone.osc.wave = OscWave::triangle;
        other.zone.b.osc.wave = OscWave::sine;
        engine.publish(std::make_unique<ProjectSnapshot>(other));
        const AudioBuffer more = play(engine, 9000,
                                      {{24000, Command::make_note_on(60, 1.0f)}, {30000, Command::make_note_off(60)}},
                                      BlockSizes::random(1, 512, 6));
        for (std::size_t c = 0; c < out.channels.size(); ++c) {
            out.channels[c].insert(out.channels[c].end(), more.channels[c].begin(), more.channels[c].end());
        }
    }
    return out;
}

// FM at `amount` with an envelope that holds at 1 from the first frame.
FmSettings fm(double ratio, double amount, double feedback = 0.0)
{
    FmSettings f;
    f.ratio = ratio;
    f.amount = amount;
    f.feedback = feedback;
    f.envelope = pun::test::instant_envelope();
    return f;
}

// A zone whose A is a SINE oscillator with `f`, held at full level.
std::unique_ptr<ProjectSnapshot> sine_zone(const FmSettings& f)
{
    auto s = std::make_unique<ProjectSnapshot>();
    s->zone.osc.wave = OscWave::sine;
    s->zone.amp = pun::test::instant_envelope();
    s->zone.fm = f;
    return s;
}

// Renders `note` held for `frames` from a fresh engine.
AudioBuffer render_zone(std::unique_ptr<ProjectSnapshot> zone, std::uint8_t note, std::int64_t frames,
                        float velocity = 1.0f)
{
    Engine engine(manual_config());
    engine.set_master_limit_on(false);
    engine.prepare(rate, 512);
    engine.publish(std::move(zone));
    return play(engine, frames, {{0, Command::make_note_on(note, velocity)}});
}

std::span<const float> window(const AudioBuffer& b, std::size_t from, std::size_t n)
{
    return std::span<const float>(b.channels[0]).subspan(from, n);
}

// J_n(x) for n >= 0. libc++ (macOS, issue #268) has no std::cyl_bessel_j:
// there, Bessel's integral (1/pi) * integral over [0, pi] of
// cos(n t - x sin t) dt, by the trapezoid rule, which converges
// geometrically for this periodic integrand (2048 steps: to rounding for
// the small n and x here).
double bessel_j(int n, double x)
{
#if defined(_LIBCPP_VERSION)
    constexpr int steps = 2048;
    const double pi = std::numbers::pi;
    double sum = 0.5 * (1.0 + std::cos(static_cast<double>(n) * pi)); // t = 0 and t = pi
    for (int k = 1; k < steps; ++k) {
        const double t = pi * static_cast<double>(k) / static_cast<double>(steps);
        sum += std::cos(static_cast<double>(n) * t - x * std::sin(t));
    }
    return sum / static_cast<double>(steps);
#else
    return std::cyl_bessel_j(static_cast<double>(n), x);
#endif
}

// J_n(x) for any integer n.
double bessel(int n, double x)
{
    const double j = bessel_j(n < 0 ? -n : n, x);
    return n < 0 && (n % 2) != 0 ? -j : j;
}

// The amplitude of sin(wc t + I sin(wm t)) at `f` (>= 0): the J_n(I) of the
// components at fc + n fm = f, less those at -f (a sine at a negative
// frequency is minus the sine at the positive one).
double fm_line(double fc, double fm_hz, double index, double f)
{
    double a = 0.0;
    for (int n = -40; n <= 40; ++n) {
        const double at = fc + n * fm_hz;
        if (std::fabs(at - f) < 1e-6) {
            a += bessel(n, index);
        } else if (std::fabs(at + f) < 1e-6) {
            a -= bessel(n, index);
        }
    }
    return std::fabs(a);
}

// A linear ramp: a read moved by d frames reads d x slope more (the linear
// resampler is exact on it), so the operator's output can be read off.
std::shared_ptr<const pun::engine::Sample> ramp_sample(double slope, std::size_t frames)
{
    std::vector<float> v(frames);
    for (std::size_t i = 0; i < frames; ++i) {
        v[i] = static_cast<float>(slope * static_cast<double>(i));
    }
    return pun::engine::Sample::make_mono(rate, v);
}

// What the operator moves a ramp's read by (frames), per output frame, for
// `f` at the root (69): the FM render less the plain one, over the slope.
std::vector<double> ramp_offsets(const FmSettings& f, std::int64_t frames)
{
    constexpr double slope = 1e-4;
    const auto zone = [&](double amount) {
        auto s = pun::test::sampler_snapshot(ramp_sample(slope, 48000), 69, pun::test::instant_envelope());
        s->zone.resampler = pun::engine::ResamplerKind::linear;
        s->zone.fm = f;
        s->zone.fm.amount = amount;
        return s;
    };
    const AudioBuffer with = render_zone(zone(f.amount), 69, frames);
    const AudioBuffer without = render_zone(zone(0.0), 69, frames);
    std::vector<double> d(static_cast<std::size_t>(frames));
    for (std::size_t i = 0; i < d.size(); ++i) {
        d[i] = (static_cast<double>(with.channels[0][i]) - static_cast<double>(without.channels[0][i])) / slope;
    }
    return d;
}

double dft(std::span<const double> x, double f)
{
    std::vector<float> v(x.size());
    for (std::size_t i = 0; i < x.size(); ++i) {
        v[i] = static_cast<float>(x[i]);
    }
    return pun::test::dft_magnitude(v, rate, f);
}

// A scene with FM everywhere: A a SAW, B a sample (live and cached notes),
// LP filter, A/B; `lfo`: an LFO on AMOUNT and one on RATIO.
AudioBuffer fm_scene(BlockSizes blocks, bool lfo)
{
    Engine engine(manual_config());
    engine.set_master_limit_on(false);
    engine.prepare(rate, 512);
    auto s = pun::test::sampler_snapshot(nullptr, 69, adsr(0.004, 0.05, 0.6f, 0.03));
    s->zone.osc.wave = OscWave::saw;
    s->zone.b.sample = stereo_sample();
    s->zone.b.root_key = 69;
    s->zone.balance = 0.5f;
    s->zone.filter.type = FilterType::low_pass;
    s->zone.filter.cutoff_hz = 3000.0;
    s->zone.fm.ratio = 2.0;
    s->zone.fm.amount = 3.0;
    s->zone.fm.feedback = 0.3;
    s->zone.fm.envelope = adsr(0.01, 0.1, 0.4f, 0.05);
    s->zone.fm.env_velocity = 0.5f;
    engine.publish(std::move(s));
    pun::test::fill_pitch_cache(engine, {71});
    (void)play(engine, 128);
    if (lfo) {
        pun::engine::ModulatorSettings m = pun::engine::default_modulator_settings(pun::engine::ModType::lfo);
        REQUIRE(engine.set_modulator(0, m) == pun::engine::ModResult::ok);
        for (const auto p : {pun::engine::SoundParam::fm_amount, pun::engine::SoundParam::fm_ratio}) {
            pun::engine::ModAssignment a;
            a.modulator = 0;
            a.target = pun::engine::sound_address(0, p);
            a.from = -0.3f;
            a.to = 0.3f;
            REQUIRE(engine.assign_modulation(a) == pun::engine::ModResult::ok);
        }
    }
    return play(engine, 24000,
                {{128, Command::make_note_on(69, 1.0f)},
                 {1828, Command::make_note_on(71, 0.7f)},
                 {3228, Command::make_note_on(74, 0.9f)},
                 {9128, Command::make_note_off(69)},
                 {12128, Command::make_note_off(71)},
                 {16128, Command::make_note_off(74)}},
                std::move(blocks));
}

} // namespace

TEST_CASE("fm: 2-op FM on a SINE gives the carrier and Bessel sidebands at ratios 1, 2 and 3.5", "[fm]")
{
    // A4: the carrier at 440 Hz, the operator at RATIO x 440, index 2. The
    // level of a line is measured against the unmodulated carrier's.
    constexpr std::size_t from = 4800;
    constexpr std::size_t n = 19200;
    const AudioBuffer plain = render_zone(sine_zone(fm(1.0, 0.0)), 69, from + n);
    const double unit = pun::test::dft_magnitude(window(plain, from, n), rate, 440.0);
    REQUIRE(unit > 0.0);
    for (const double ratio : {1.0, 2.0, 3.5}) {
        for (const double index : {0.5, 2.0}) {
            const AudioBuffer out = render_zone(sine_zone(fm(ratio, index)), 69, from + n);
            const double fm_hz = 440.0 * ratio;
            for (int k = -4; k <= 4; ++k) {
                const double f = std::fabs(440.0 + k * fm_hz);
                if (f < 20.0) {
                    continue;
                }
                const double expected = fm_line(440.0, fm_hz, index, f);
                const double measured = pun::test::dft_magnitude(window(out, from, n), rate, f) / unit;
                INFO("ratio " << ratio << " index " << index << " line " << k << " at " << f << " Hz");
                CHECK(measured == Approx(expected).margin(1e-4));
            }
        }
    }
    // FINE moves the operator in cents: RATIO 3.5 + 50 cents puts the first
    // upper sideband at 440 + 1540 x 2^(1/24).
    FmSettings fine = fm(3.5, 2.0);
    fine.fine_cents = 50.0;
    const AudioBuffer out = render_zone(sine_zone(fine), 69, from + n);
    const double up = 440.0 + 1540.0 * std::exp2(50.0 / 1200.0);
    CHECK(pun::test::dft_magnitude(window(out, from, n), rate, up) / unit == Approx(bessel(1, 2.0)).margin(1e-4));
    CHECK(pun::test::dft_magnitude(window(out, from, n), rate, 1980.0) / unit < 0.02);
}

TEST_CASE("fm: the FM envelope shapes AMOUNT over the note, from note on to its release", "[fm]")
{
    // AMOUNT 4, the envelope A 10 ms, D 100 ms, S 0.3, R 50 ms; the amp
    // holds, and outlives the FM release.
    FmSettings f = fm(2.0, 4.0);
    f.envelope = adsr(0.010, 0.100, 0.3f, 0.050);
    Engine engine(manual_config());
    engine.set_master_limit_on(false);
    engine.prepare(rate, 512);
    auto zone = sine_zone(f);
    zone->zone.amp = adsr(0.0, 0.0, 1.0f, 0.4);
    engine.publish(std::move(zone));
    pun::engine::AmpEnvelope reference;
    reference.start(f.envelope, rate);
    constexpr std::int64_t off = 9600;
    AudioBuffer sustain;
    for (std::int64_t t = 0; t < 16000; t += 128) {
        Script script;
        if (t == 0) {
            script.push_back({0, Command::make_note_on(69, 1.0f)});
        }
        if (t == off) {
            script.push_back({off, Command::make_note_off(69)});
        }
        const AudioBuffer b = play(engine, 128, script);
        if (t >= 8192 && t < 8192 + 1024) { // at the sustain: index 1.2
            for (std::size_t c = 0; c < 2; ++c) {
                sustain.channels.resize(2);
                sustain.channels[c].insert(sustain.channels[c].end(), b.channels[c].begin(), b.channels[c].end());
            }
        }
        for (int i = 0; i < 128; ++i) {
            if (t + i == off) {
                reference.release();
            }
            (void)reference.next();
        }
        INFO("frame " << t + 128);
        const auto info = engine.voices().info(0);
        CHECK(info.fm_envelope_level == Approx(reference.level()).margin(1e-6));
        CHECK(info.fm_index == Approx(4.0 * reference.level()).margin(1e-5));
        if (t + 128 < off) {
            CHECK(info.envelope_level == 1.0f); // the amp is not the FM's
        }
    }
    // After the FM release the note sounds on, unmodulated.
    CHECK(engine.voices().active_voices() == 1);
    CHECK(engine.voices().info(0).fm_index == 0.0);
    // At the sustain the spectrum is index 4 x 0.3.
    const double j0 = pun::test::dft_magnitude(window(sustain, 0, 1024), rate, 440.0);
    const double j1 = pun::test::dft_magnitude(window(sustain, 0, 1024), rate, 1320.0);
    CHECK(j1 / j0 == Approx(fm_line(440.0, 880.0, 1.2, 1320.0) / fm_line(440.0, 880.0, 1.2, 440.0)).epsilon(0.03));
    // A new sound's FM: A 1 ms, D 800 ms, S 0.3, R 300 ms, VEL 0, AMOUNT 0.
    const FmSettings fresh;
    CHECK(fresh.envelope == adsr(0.001, 0.8, 0.3f, 0.3));
    CHECK(fresh.env_velocity == 0.0f);
    CHECK(fresh.amount == 0.0);
    CHECK(fresh.ratio == 1.0);
    CHECK(fresh.feedback == 0.0);
    CHECK(pun::engine::SamplerZone{}.fm == fresh);
}

TEST_CASE("fm: VEL scales AMOUNT by velocity", "[fm]")
{
    struct Case {
        float vel;
        float velocity;
        double scale;
    };
    constexpr std::size_t from = 2400;
    constexpr std::size_t n = 9600;
    for (const Case c : {Case{0.0f, 0.3f, 1.0}, Case{1.0f, 1.0f, 1.0}, Case{1.0f, 0.5f, 0.5}, Case{0.5f, 0.5f, 0.75}}) {
        INFO("VEL " << c.vel << " velocity " << c.velocity);
        FmSettings f = fm(3.5, 2.0);
        f.env_velocity = c.vel;
        Engine engine(manual_config());
        engine.set_master_limit_on(false);
        engine.prepare(rate, 512);
        engine.publish(sine_zone(f));
        const AudioBuffer out = play(engine, from + n, {{0, Command::make_note_on(69, c.velocity)}});
        const double index = 2.0 * c.scale;
        CHECK(engine.voices().info(0).fm_index == Approx(index).epsilon(1e-6));
        CHECK(engine.voices().info(0).fm_envelope_level == 1.0f); // before VEL
        // The first sideband against the carrier (the level follows velocity too).
        const double carrier = pun::test::dft_magnitude(window(out, from, n), rate, 440.0);
        const double side = pun::test::dft_magnitude(window(out, from, n), rate, 1980.0);
        CHECK(side / carrier == Approx(bessel(1, index) / bessel(0, index)).epsilon(0.01));
    }
}

TEST_CASE("fm: FEEDBACK turns the operator from a sine towards a saw", "[fm]")
{
    // The operator read off a ramp: its harmonics at 440 x n, against the
    // first. A saw has 1/2, 1/3, 1/4.
    constexpr std::size_t from = 4800;
    constexpr std::size_t n = 19200;
    double last2 = -1.0;
    double last3 = -1.0;
    for (const double feedback : {0.0, 0.25, 0.5, 0.75, 1.0}) {
        const std::vector<double> d = ramp_offsets(fm(1.0, 1.0, feedback), from + n);
        const std::span<const double> w(d.data() + from, n);
        const double h1 = dft(w, 440.0);
        const double h2 = dft(w, 880.0) / h1;
        const double h3 = dft(w, 1320.0) / h1;
        const double h4 = dft(w, 1760.0) / h1;
        INFO("feedback " << feedback << ": " << h2 << " " << h3 << " " << h4);
        if (feedback == 0.0) {
            CHECK(h2 < 1e-3);
            CHECK(h3 < 1e-3);
        } else {
            CHECK(h2 > last2);
            CHECK(h3 > last3);
        }
        if (feedback == 1.0) { // saw-like: falling roughly as 1 / n
            CHECK(h2 > 0.35);
            CHECK(h2 < 0.55);
            CHECK(h3 > 0.18);
            CHECK(h3 < 0.36);
            CHECK(h4 > 0.1);
            CHECK(h4 < 0.27);
        }
        last2 = h2;
        last3 = h3;
    }
}

TEST_CASE("fm: a TRIANGLE under FM keeps its level, and holds it", "[fm]")
{
    // Issue #182: the integrator took the move of the sample being made, not
    // the delayed square's it is output with, and under FM a TRIANGLE grew
    // far past its level (+20 dB at RATIO 2, AMOUNT 1.2, an octave up).
    // (A DC of its own is fine: a sideband of a whole RATIO lands on 0 Hz.)
    constexpr std::size_t from = 4800;
    constexpr std::size_t n = 48000;
    const auto triangle = [](const FmSettings& f) {
        auto z = sine_zone(f);
        z->zone.osc.wave = OscWave::triangle;
        return z;
    };
    const AudioBuffer plain = render_zone(triangle(fm(2.0, 0.0)), 72, from + n);
    const double level = pun::test::rms(window(plain, from, n));
    REQUIRE(level > 0.3);
    for (const double ratio : {1.0, 2.0, 5.0}) {
        for (const double index : {0.5, 1.2, 3.0}) {
            const AudioBuffer out = render_zone(triangle(fm(ratio, index)), 72, from + 2 * n);
            const auto w = window(out, from, n);
            INFO("ratio " << ratio << " index " << index);
            CHECK(pun::test::rms(w) == Approx(level).epsilon(0.25)); // phase modulation keeps the level
            CHECK(pun::test::peak(w) < 0.75);
            // A second later it is where it was: nothing builds up.
            CHECK(pun::test::rms(window(out, from + n, n)) == Approx(pun::test::rms(w)).epsilon(0.05));
        }
    }
}

TEST_CASE("fm: on a sample the read moves by index x one period / 2 pi; the pitch stays", "[fm]")
{
    // On a ramp the move is exact: index 1.5 at the root (440 Hz) moves the
    // read by up to 1.5 x (48000 / 440) / 2 pi frames, as a sine at RATIO 2.
    {
        const std::vector<double> d = ramp_offsets(fm(2.0, 1.5), 4800);
        const double reach = 1.5 * (48000.0 / 440.0) / (2.0 * std::numbers::pi);
        double peak = 0.0;
        for (std::size_t i = 64; i < d.size(); ++i) { // from where the read can reach back
            const double expected = reach * std::sin(2.0 * std::numbers::pi * 880.0 * static_cast<double>(i) / rate);
            REQUIRE(d[i] == Approx(expected).margin(2e-3 * reach));
            peak = std::max(peak, std::fabs(d[i]));
        }
        CHECK(peak == Approx(reach).epsilon(1e-3));
    }
    // A 440 Hz sine at the root, from a cached copy (71) and live (74): the
    // carrier stays at the note's pitch and the sidebands at RATIO 3.5 come
    // in at the oscillator's levels.
    constexpr std::size_t from = 14400;
    constexpr std::size_t n = 9600;
    struct Note {
        std::uint8_t note;
        double tolerance;
        bool live;
    };
    for (const Note k : {Note{69, 1e-4, false}, Note{71, 1e-3, false}, Note{74, 1e-3, true}}) {
        for (const double index : {0.0, 1.0}) {
            Engine engine(manual_config());
            engine.set_master_limit_on(false);
            engine.prepare(rate, 512);
            auto s = pun::test::sampler_snapshot(pun::test::a440_sample(), 69, pun::test::instant_envelope());
            s->zone.fm = fm(3.5, index);
            engine.publish(std::move(s));
            pun::test::fill_pitch_cache(engine, {71});
            (void)play(engine, 128);
            const AudioBuffer out = play(engine, 128 + from + n, {{128, Command::make_note_on(k.note, 1.0f)}});
            REQUIRE(engine.voices().info(0).source ==
                    (k.note == 69 ? pun::engine::KeySource::root
                                  : k.live ? pun::engine::KeySource::live : pun::engine::KeySource::cached));
            const double fc = pun::test::note_frequency(k.note);
            const auto w = window(out, 128 + from, n);
            INFO("note " << int(k.note) << " index " << index);
            const double peak = pun::test::peak_frequency(w, rate, fc * 0.9, fc * 1.1);
            CHECK(std::fabs(pun::test::cents_between(peak, fc)) < 1.0);
            const double carrier = pun::test::dft_magnitude(w, rate, fc);
            const double up = pun::test::dft_magnitude(w, rate, fc + 3.5 * fc) / carrier;
            const double down = pun::test::dft_magnitude(w, rate, 2.5 * fc) / carrier; // fc - 3.5 fc, folded
            const double expected = index > 0.0 ? bessel(1, index) / bessel(0, index) : 0.0;
            CHECK(up == Approx(expected).margin(k.tolerance));
            CHECK(down == Approx(expected).margin(k.tolerance));
        }
    }
}

TEST_CASE("fm: AMOUNT 0 renders as before FM", "[fm][sets]")
{
    // Hashes of the same scenes rendered at origin/main e2178c1, before FM.
    CHECK(fnv1a(before_scene(0)) == pun::test::platform_hash(0xbf86011a19cbb07full, 0x185273bbc6ceaf6full, 0x5265af391e81074bull));
    CHECK(fnv1a(before_scene(1)) == pun::test::platform_hash(0x4d0a2bb780afbfbbull, 0x4d0a2bb780afbfbbull, 0xe7ef5796a01a246bull));
    CHECK(fnv1a(before_scene(2)) == pun::test::platform_hash(0x58ccc31a2db9a8f0ull, 0x5504bf373c0e478aull, 0x27f6b8205b155de6ull));
}

TEST_CASE("fm: a render is the same however it is split, and the same again", "[fm]")
{
    const std::uint64_t fixed = fnv1a(fm_scene(BlockSizes::fixed(128), false));
    CHECK(fnv1a(fm_scene(BlockSizes::random(1, 512, 9), false)) == fixed);
    CHECK(fnv1a(fm_scene(BlockSizes::fixed(37), false)) == fixed);
    // Modulated: the same render twice.
    const std::uint64_t moved = fnv1a(fm_scene(BlockSizes::random(1, 512, 4), true));
    CHECK(fnv1a(fm_scene(BlockSizes::random(1, 512, 4), true)) == moved);
    CHECK(moved != fixed);
}

TEST_CASE("fm: its parameters are sound targets in slot A, AMOUNT moving the index", "[fm][modulation]")
{
    using pun::engine::SoundParam;
    for (const SoundParam p : {SoundParam::fm_ratio, SoundParam::fm_fine, SoundParam::fm_amount, SoundParam::fm_feedback,
                               SoundParam::fm_attack, SoundParam::fm_decay, SoundParam::fm_sustain,
                               SoundParam::fm_release, SoundParam::fm_vel}) {
        INFO("param " << int(p));
        CHECK(pun::engine::sound_address(0, p).slot == pun::engine::sound_slot_a);
        CHECK(pun::engine::ModParamIndex(16).valid(pun::engine::sound_address(3, p)));
    }
    CHECK(pun::engine::sound_param_spec(SoundParam::fm_amount).max == 10.0f);
    CHECK(pun::engine::sound_param_spec(SoundParam::fm_ratio).min == 0.5f);
    CHECK(pun::engine::sound_param_spec(SoundParam::fm_ratio).max == 16.0f);
    CHECK(pun::engine::sound_param_spec(SoundParam::fm_fine).min == -50.0f);
    // A MACRO at 1 with TO 0.5 on AMOUNT (base 2 of 10): index 2 + 5 = 7.
    Engine engine(manual_config());
    engine.set_master_limit_on(false);
    engine.prepare(rate, 512);
    engine.publish(sine_zone(fm(2.0, 2.0)));
    pun::engine::ModulatorSettings m = pun::engine::default_modulator_settings(pun::engine::ModType::macro);
    m.values[static_cast<std::size_t>(pun::engine::MacroSetting::value)] = 1.0f;
    m.values[static_cast<std::size_t>(pun::engine::MacroSetting::smoothing_ms)] = 0.0f;
    REQUIRE(engine.set_modulator(0, m) == pun::engine::ModResult::ok);
    pun::engine::ModAssignment a;
    a.modulator = 0;
    a.target = pun::engine::sound_address(0, SoundParam::fm_amount);
    a.from = 0.0f;
    a.to = 0.5f;
    REQUIRE(engine.assign_modulation(a) == pun::engine::ModResult::ok);
    (void)play(engine, 4800, {{0, Command::make_note_on(69, 1.0f)}});
    CHECK(engine.voices().info(0).fm_index == Approx(7.0).epsilon(1e-5));
    // A modulated AMOUNT on a zone at 0 turns FM on.
    Engine off(manual_config());
    off.prepare(rate, 512);
    off.publish(sine_zone(fm(2.0, 0.0)));
    REQUIRE(off.set_modulator(0, m) == pun::engine::ModResult::ok);
    REQUIRE(off.assign_modulation(a) == pun::engine::ModResult::ok);
    (void)play(off, 4800, {{0, Command::make_note_on(69, 1.0f)}});
    CHECK(off.voices().info(0).fm_index == Approx(5.0).epsilon(1e-5));
}

TEST_CASE("fm: the set state carries it, clamped", "[fm][sets]")
{
    pun::engine::SamplerZone z;
    z.fm = fm(3.5, 4.5, 0.25);
    z.fm.fine_cents = -12.5;
    z.fm.env_velocity = 0.75f;
    const pun::engine::SetTrack t = pun::engine::set_track_of(z);
    CHECK(t.fm == z.fm);
    CHECK(pun::engine::zone_of(t).fm == z.fm);
    pun::engine::SetState s;
    s.tracks.resize(1);
    s.tracks[0].fm.ratio = 99.0;
    s.tracks[0].fm.amount = -1.0;
    s.tracks[0].fm.fine_cents = std::nan("");
    s.tracks[0].fm.feedback = 2.0;
    pun::engine::clamp_set_state(s);
    CHECK(s.tracks[0].fm.ratio == FmSettings::max_ratio);
    CHECK(s.tracks[0].fm.amount == 0.0);
    CHECK(s.tracks[0].fm.fine_cents == 0.0);
    CHECK(s.tracks[0].fm.feedback == 1.0);
}

TEST_CASE("fm: the operator's sine is within 1e-7", "[fm]")
{
    double worst = 0.0;
    for (int i = -200000; i <= 200000; ++i) {
        const double x = static_cast<double>(i) * 0.000137;
        worst = std::max(worst, std::fabs(pun::engine::fm_sine(x) - std::sin(2.0 * std::numbers::pi * x)));
    }
    CHECK(worst < 1e-7);
}

TEST_CASE("fm changing every block runs under the audio-thread guard", "[fm][realtime][rt-guard]")
{
    pun::test::ViolationLog log;
    {
        EngineConfig config = manual_config();
        config.voices = 6; // steals: the FM moves with a stolen note
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        config.housekeeping_period = std::chrono::milliseconds{1};
        Engine engine(config);
        engine.prepare(rate, 256);
        const auto sample = pun::test::a440_sample();
        std::vector<float> left(256);
        std::vector<float> right(256);
        float* channels[] = {left.data(), right.data()};
        BlockSizes blocks = BlockSizes::random(1, 256, 13);
        pun::engine::ModulatorSettings m = pun::engine::default_modulator_settings(pun::engine::ModType::lfo);
        REQUIRE(engine.set_modulator(0, m) == pun::engine::ModResult::ok);
        pun::engine::ModAssignment a;
        a.modulator = 0;
        a.target = pun::engine::sound_address(0, pun::engine::SoundParam::fm_amount);
        a.from = 0.0f;
        a.to = 0.4f;
        REQUIRE(engine.assign_modulation(a) == pun::engine::ModResult::ok);
        for (int i = 0; i < 2000; ++i) {
            if (i % 3 == 0) {
                auto s = pun::test::sampler_snapshot(sample, 69, adsr(0.001, 0.02, 0.7f, 0.01 * (i % 4)));
                if ((i / 30) % 3 == 1) {
                    s->zone.osc.wave = static_cast<OscWave>(1 + (i / 90) % 5);
                }
                s->zone.fm = fm(0.5 + 0.5 * (i % 31), (i / 50) % 4 == 0 ? 0.0 : 0.25 * (i % 41), 0.1 * (i % 11));
                s->zone.fm.envelope = adsr(0.002 * (i % 7), 0.01 * (i % 11), 0.1f * static_cast<float>(i % 11),
                                           0.005 * (i % 9));
                s->zone.fm.env_velocity = 0.1f * static_cast<float>(i % 11);
                engine.publish(std::move(s));
            }
            if (i % 5 == 0) { // 69 the root, 71 and 72 live
                (void)engine.push_command(Command::make_note_on(static_cast<std::uint8_t>(69 + i % 4),
                                                                0.2f + 0.1f * static_cast<float>(i % 8),
                                                                static_cast<std::uint32_t>(i % 100)));
            }
            if (i % 13 == 0) {
                (void)engine.push_command(Command::make_note_off(static_cast<std::uint8_t>(69 + i % 4), 0));
            }
            if (i % 401 == 0) {
                (void)engine.panic();
            }
            engine.render(channels, 2, blocks.next());
            pun::engine::Event e{};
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
