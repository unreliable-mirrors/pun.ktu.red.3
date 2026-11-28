// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// DISTORTION (issue #44, ADR 0060): Drive, Tone, Type (SOFT / HARD / FOLD),
// Mix, Output and Auto Gain (on by default), 4x oversampled.
//
// Measured here: the transfer curve of every type (statically and through
// the oversampled path), aliasing against a shaper without oversampling,
// Auto Gain's level across Drive, Tone, the phase delay the IIR halfbands
// add (and what it does to a Mix of 0.5), click-free parameter moves,
// state copy, and the effect in a track's chain under the audio-thread
// guard. The numbers are printed for the ADR.

#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/effect.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/fx_chain.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <random>
#include <string>
#include <vector>

using pun::engine::Command;
using pun::engine::DistortionEffect;
using pun::engine::EffectParams;
using pun::engine::EffectType;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::Event;

namespace {

constexpr double rate = 48000.0;
constexpr std::uint32_t block = 128;
constexpr double pi = 3.14159265358979323846;

using D = DistortionEffect;

EffectParams params(float drive_db, int type, bool auto_gain = true, float tone = 1.0f, float output_db = 0.0f)
{
    EffectParams p = pun::engine::default_effect_params(EffectType::distortion);
    p.values[D::drive] = drive_db;
    p.values[D::type] = static_cast<float>(type);
    p.values[D::auto_gain] = auto_gain ? 1.0f : 0.0f;
    p.values[D::tone] = tone;
    p.values[D::output] = output_db;
    return p;
}

std::unique_ptr<D> prepared(const EffectParams& p)
{
    auto e = std::make_unique<D>();
    e->set_params(p); // so prepare's reset starts on these
    e->prepare(rate, block);
    e->set_params(p);
    return e;
}

// Runs `e` over the signal in blocks, in place (both sides the same input).
void run(D& e, std::vector<float>& l, std::vector<float>& r)
{
    for (std::size_t at = 0; at < l.size(); at += block) {
        const auto n = static_cast<std::uint32_t>(std::min<std::size_t>(block, l.size() - at));
        e.process(l.data() + at, r.data() + at, n);
    }
}

std::vector<float> sine(double hz, float amplitude, std::size_t frames)
{
    std::vector<float> s(frames);
    for (std::size_t i = 0; i < frames; ++i) {
        s[i] = amplitude * static_cast<float>(std::sin(2.0 * pi * hz * static_cast<double>(i) / rate));
    }
    return s;
}

double rms(const std::vector<float>& s, std::size_t from, std::size_t to)
{
    double sum = 0.0;
    for (std::size_t i = from; i < to; ++i) {
        sum += static_cast<double>(s[i]) * s[i];
    }
    return std::sqrt(sum / static_cast<double>(to - from));
}

double db(double ratio)
{
    return 20.0 * std::log10(ratio);
}

// In place radix-2 FFT.
void fft(std::vector<std::complex<double>>& a)
{
    const std::size_t n = a.size();
    for (std::size_t i = 1, j = 0; i < n; ++i) {
        std::size_t bit = n >> 1;
        for (; j & bit; bit >>= 1) {
            j ^= bit;
        }
        j ^= bit;
        if (i < j) {
            std::swap(a[i], a[j]);
        }
    }
    for (std::size_t len = 2; len <= n; len <<= 1) {
        const double ang = -2.0 * pi / static_cast<double>(len);
        const std::complex<double> wl(std::cos(ang), std::sin(ang));
        for (std::size_t i = 0; i < n; i += len) {
            std::complex<double> w(1.0, 0.0);
            for (std::size_t k = 0; k < len / 2; ++k) {
                const auto u = a[i + k];
                const auto v = a[i + k + len / 2] * w;
                a[i + k] = u + v;
                a[i + k + len / 2] = u - v;
                w *= wl;
            }
        }
    }
}

// Aliasing of a shaped sine on an exact bin (bin `k` of `n`, k odd, n a
// power of two, so a harmonic's alias never lands on a harmonic): the power
// in every bin up to 20 kHz that is not a harmonic, against the total, in
// dB.
double alias_db(const std::vector<float>& s, std::size_t n, std::size_t k)
{
    std::vector<std::complex<double>> a(n);
    for (std::size_t i = 0; i < n; ++i) {
        a[i] = s[s.size() - n + i];
    }
    fft(a);
    const auto top = static_cast<std::size_t>(20000.0 / rate * static_cast<double>(n));
    double harmonic = 0.0;
    double alias = 0.0;
    for (std::size_t b = 1; b <= top; ++b) {
        const double p = std::norm(a[b]);
        (b % k == 0 ? harmonic : alias) += p;
    }
    return 10.0 * std::log10(alias / (harmonic + alias));
}

// The amplitude and phase of `hz` in the last `n` frames (a whole number of
// cycles).
std::complex<double> tone_at(const std::vector<float>& s, double hz, std::size_t n)
{
    std::complex<double> acc;
    const std::size_t from = s.size() - n;
    for (std::size_t i = from; i < s.size(); ++i) {
        const double ph = 2.0 * pi * hz * static_cast<double>(i) / rate;
        acc += static_cast<double>(s[i]) * std::complex<double>(std::cos(ph), -std::sin(ph));
    }
    return acc * (2.0 / static_cast<double>(n));
}

float max_jump(const std::vector<float>& s, std::size_t from, std::size_t to)
{
    float m = 0.0f;
    for (std::size_t i = from + 1; i < to; ++i) {
        m = std::max(m, std::fabs(s[i] - s[i - 1]));
    }
    return m;
}

EngineConfig manual_config()
{
    EngineConfig config = pun::test::manual_pitch_cache({}, 12);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    return config;
}

void render(Engine& engine, std::vector<float>& left, std::vector<float>& right)
{
    left.assign(block, 0.0f);
    right.assign(block, 0.0f);
    float* outputs[] = {left.data(), right.data()};
    engine.render(outputs, 2, block);
    Event e{};
    while (engine.pop_event(e)) {
    }
}

} // namespace

TEST_CASE("distortion: transfer curves per type", "[fx][distortion]")
{
    // SOFT: odd, slope 1 at 0, rising smoothly into the ceiling at |x| = 3.
    CHECK(D::shape(D::soft, 0.0f) == 0.0f);
    CHECK(D::shape(D::soft, 0.01f) == Catch::Approx(0.01f).margin(1e-5));
    CHECK(D::shape(D::soft, 0.5f) == Catch::Approx(0.5 * 27.25 / 29.25).margin(1e-6));
    CHECK(D::shape(D::soft, 1.0f) == Catch::Approx(28.0 / 36.0).margin(1e-6));
    CHECK(D::shape(D::soft, 3.0f) == 1.0f);
    CHECK(D::shape(D::soft, 2.999f) == Catch::Approx(1.0f).margin(1e-5)); // no corner
    CHECK(D::shape(D::soft, 10.0f) == 1.0f);
    float prev = -1.0f;
    for (float x = -4.0f; x <= 4.0f; x += 0.01f) {
        const float v = D::shape(D::soft, x);
        CHECK(v >= prev);                                // monotonic
        CHECK(D::shape(D::soft, -x) == Catch::Approx(-v)); // odd
        CHECK(std::fabs(v) <= 1.0f);
        CHECK(std::fabs(v) <= std::fabs(x) + 1e-6f); // never above the input
        prev = v;
    }
    // HARD: the input, clamped.
    CHECK(D::shape(D::hard, 0.7f) == 0.7f);
    CHECK(D::shape(D::hard, -0.99f) == -0.99f);
    CHECK(D::shape(D::hard, 1.5f) == 1.0f);
    CHECK(D::shape(D::hard, -20.0f) == -1.0f);
    // FOLD: up to 1 at x = 1, back through 0 at 2, -1 at 3, period 4.
    CHECK(D::shape(D::fold, 0.0f) == 0.0f);
    CHECK(D::shape(D::fold, 0.4f) == Catch::Approx(0.4f));
    CHECK(D::shape(D::fold, 1.0f) == Catch::Approx(1.0f));
    CHECK(D::shape(D::fold, 1.5f) == Catch::Approx(0.5f));
    CHECK(D::shape(D::fold, 2.0f) == Catch::Approx(0.0f).margin(1e-6));
    CHECK(D::shape(D::fold, 3.0f) == Catch::Approx(-1.0f));
    CHECK(D::shape(D::fold, 4.25f) == Catch::Approx(0.25f));
    CHECK(D::shape(D::fold, -1.5f) == Catch::Approx(-0.5f));
    CHECK(D::shape(D::fold, -5.0f) == Catch::Approx(-1.0f));

    // Through the effect (4x up, shaper, 4x down, Tone wide open): a DC of
    // x settles on shape(Drive * x). Auto Gain off, Output 0 dB.
    for (const int type : {D::soft, D::hard, D::fold}) {
        for (const float drive_db : {0.0f, 6.0f, 12.0f}) {
            for (const float x : {-0.9f, -0.35f, 0.05f, 0.3f, 0.6f, 0.95f}) {
                auto e = prepared(params(drive_db, type, false, 1.0f));
                std::vector<float> l(4800, x);
                std::vector<float> r(4800, -x);
                run(*e, l, r);
                const float expected = D::shape(type, x * std::pow(10.0f, drive_db / 20.0f));
                CAPTURE(type, drive_db, x);
                CHECK(l.back() == Catch::Approx(expected).margin(2e-4));
                CHECK(r.back() == Catch::Approx(-expected).margin(2e-4));
            }
        }
    }
}

TEST_CASE("distortion: 4x oversampling keeps aliasing low", "[fx][distortion]")
{
    // A sine on an odd bin of 8192 (bin 171: 1002 Hz; bin 853: 4998 Hz):
    // its harmonics are on multiples of the bin, their aliases between
    // them. Against the same curve without oversampling. The limits hold
    // at 1 kHz; at 5 kHz, HARD and FOLD at high Drive put so much above
    // 4x's Nyquist that only the improvement is checked.
    constexpr std::size_t n = 8192;
    std::printf("distortion aliasing, sine at -6 dBFS, power off the harmonics up to 20 kHz (4x / none):\n");
    for (const std::size_t k : {std::size_t{171}, std::size_t{853}}) {
        const double hz = rate * static_cast<double>(k) / static_cast<double>(n);
        for (const int type : {D::soft, D::hard, D::fold}) {
            for (const float drive_db : {6.0f, 12.0f, 24.0f}) {
                const auto in = sine(hz, 0.5f, 3 * n);
                const float g = std::pow(10.0f, drive_db / 20.0f);
                std::vector<float> naive(in.size());
                for (std::size_t i = 0; i < in.size(); ++i) {
                    naive[i] = D::shape(type, in[i] * g);
                }
                auto e = prepared(params(drive_db, type, false, 1.0f));
                auto l = in;
                auto r = in;
                run(*e, l, r);
                const double os = alias_db(l, n, k);
                const double plain = alias_db(naive, n, k);
                std::printf("  %4.0f Hz %s drive %2.0f dB: %6.1f / %6.1f dB\n", hz, D::type_name(type),
                            static_cast<double>(drive_db), os, plain);
                CAPTURE(hz, type, drive_db, os, plain);
                if (plain > -100.0) {
                    // 15 dB better; 14 for FOLD at 5 kHz and Drive 24, whose
                    // aliases fill the top octave, which Tone 1 no longer
                    // low-passes (issue #70: 14.8 dB; over 15 with the old 20 kHz low-pass).
                    CHECK(os < plain - (type == D::fold && k == 853 && drive_db > 20.0f ? 14.0 : 15.0));
                } else { // not clipping: nothing to alias
                    CHECK(os < -120.0);
                }
                if (k == 171) {
                    const double limit = type == D::soft ? -90.0 : type == D::hard ? -60.0 : -40.0;
                    CHECK(os < limit);
                }
            }
        }
    }
}

TEST_CASE("distortion: Auto Gain holds the level across Drive", "[fx][distortion]")
{
    // A 220 Hz sine at -12 dBFS, and white noise at -20 dBFS RMS. Drive
    // from 0 to 48 dB, settled for 0.5 s, measured over 0.5 s, against the
    // clean level: the same input through Tone alone (HARD at Drive 0 dB
    // is linear at these levels). Tone open (no low-pass), half way through
    // its top blend (0.975), and half way (2.2 kHz).
    std::vector<std::vector<float>> inputs;
    inputs.push_back(sine(220.0, 0.25f, 48000));
    {
        std::mt19937 rng(7);
        std::normal_distribution<float> noise(0.0f, 0.1f);
        std::vector<float> s(48000);
        for (float& v : s) {
            v = noise(rng);
        }
        inputs.push_back(std::move(s));
    }
    const auto level_of = [](const std::vector<float>& in, const EffectParams& q) {
        auto e = prepared(q);
        auto l = in;
        auto r = in;
        run(*e, l, r);
        return rms(l, 24000, 48000);
    };
    double worst_on = 0.0;
    for (std::size_t which = 0; which < inputs.size(); ++which) {
        const auto& in = inputs[which];
        for (const float tone : {1.0f, 0.975f, 0.5f}) { // open, half way through the top blend, half way
            const double clean = level_of(in, params(0.0f, D::hard, false, tone));
            for (const int type : {D::soft, D::hard, D::fold}) {
                double lo_on = 1e9;
                double hi_on = -1e9;
                double lo_off = 1e9;
                double hi_off = -1e9;
                for (float drive_db = 0.0f; drive_db <= 48.0f; drive_db += 6.0f) {
                    const double on = db(level_of(in, params(drive_db, type, true, tone)) / clean);
                    const double off = db(level_of(in, params(drive_db, type, false, tone)) / clean);
                    lo_on = std::min(lo_on, on);
                    hi_on = std::max(hi_on, on);
                    lo_off = std::min(lo_off, off);
                    hi_off = std::max(hi_off, off);
                    worst_on = std::max(worst_on, std::fabs(on));
                }
                std::printf("distortion Auto Gain, %s, Tone %.3f, %s, drive 0..48 dB: on %+.2f..%+.2f dB, "
                            "off %+.2f..%+.2f dB\n",
                            which == 0 ? "sine 220 Hz -12 dBFS" : "noise -20 dBFS", static_cast<double>(tone),
                            D::type_name(type), lo_on, hi_on, lo_off, hi_off);
                CAPTURE(which, tone, type, lo_on, hi_on, lo_off, hi_off);
                CHECK(lo_on > -0.5);
                CHECK(hi_on < 0.5);
                CHECK(hi_off - lo_off > 10.0); // what it holds back
            }
        }
    }
    std::printf("distortion Auto Gain: largest error %.2f dB\n", worst_on);
}

TEST_CASE("distortion: Tone low-passes after the shaper; Output sets the level", "[fx][distortion]")
{
    CHECK(D::tone_hz(0.0f) == Catch::Approx(500.0f));
    CHECK(D::tone_hz(1.0f) == Catch::Approx(20000.0f));
    CHECK(D::tone_hz(0.5f) == Catch::Approx(std::sqrt(500.0f * 20000.0f)));
    // Tone opens over the top 5% (issue #70): no blend below, all input at 1.
    CHECK(D::tone_open(0.0f) == 0.0f);
    CHECK(D::tone_open(0.8f) == 0.0f);
    CHECK(D::tone_open(0.95f) == 0.0f);
    CHECK(D::tone_open(0.975f) == Catch::Approx(0.5f));
    CHECK(D::tone_open(1.0f) == 1.0f);
    for (int k = 1; k <= 100; ++k) { // rising, by small steps
        const float t0 = 0.95f + 0.0005f * static_cast<float>(k - 1);
        const float t1 = t0 + 0.0005f;
        CHECK(D::tone_open(t1) >= D::tone_open(t0));
        CHECK(D::tone_open(t1) - D::tone_open(t0) < 0.016f);
    }

    // A small signal (the curves' linear part), Auto Gain off, Drive 0.
    const auto gain_at = [](double hz, float tone, float output_db) {
        auto e = prepared(params(0.0f, D::hard, false, tone, output_db));
        auto l = sine(hz, 0.01f, 9600);
        auto r = l;
        run(*e, l, r);
        return std::abs(tone_at(l, hz, 4800)) / 0.01;
    };
    CHECK(db(gain_at(1000.0, 1.0f, 0.0f)) == Catch::Approx(0.0).margin(0.05));
    CHECK(db(gain_at(5000.0, 1.0f, 0.0f)) == Catch::Approx(0.0).margin(0.3));
    // 500 Hz: -3 dB at the corner, one-pole slope above it.
    CHECK(db(gain_at(500.0, 0.0f, 0.0f)) == Catch::Approx(-3.0).margin(0.2));
    CHECK(db(gain_at(5000.0, 0.0f, 0.0f)) == Catch::Approx(-20.0).margin(1.0));
    // Below the top 5% the low-pass is untouched: at 0.95 its corner is
    // 16.6 kHz (-3 dB there, the halfbands adding a little).
    CHECK(db(gain_at(D::tone_hz(0.95f), 0.95f, 0.0f)) == Catch::Approx(-3.0).margin(0.4));
    // Output.
    CHECK(db(gain_at(1000.0, 1.0f, -12.0f)) == Catch::Approx(-12.0).margin(0.05));
    CHECK(db(gain_at(1000.0, 1.0f, 6.0f)) == Catch::Approx(6.0).margin(0.05));

    // The halfbands' passband and phase delay (IIR: no latency to report,
    // but about 4 frames of phase delay at low frequencies), and a Mix of
    // 0.5 against the plain dry signal, which combs (the chain blends
    // against a phase-matched dry since issue #63: tested below).
    std::printf("distortion small-signal response (Tone open, Drive 0):\n");
    for (const double hz : {100.0, 1000.0, 5000.0, 8000.0, 10000.0, 12000.0, 14000.0, 15000.0, 16000.0, 17000.0, 18000.0, 19000.0, 20000.0}) {
        auto e = prepared(params(0.0f, D::hard, false, 1.0f));
        const auto dry = sine(hz, 0.01f, 9600);
        auto l = dry;
        auto r = dry;
        run(*e, l, r);
        const auto wet = tone_at(l, hz, 4800);
        const auto ref = tone_at(dry, hz, 4800);
        const auto h = wet / ref;
        const double delay = -std::arg(h) / (2.0 * pi * hz) * rate;
        const double mix = std::abs(0.5 * (wet + ref)) / std::abs(ref);
        std::printf("  %6.0f Hz: %+6.2f dB, phase delay %5.2f frames; Mix 0.5: %+6.2f dB\n", hz, db(std::abs(h)),
                    delay, db(mix));
        CHECK(db(std::abs(h)) > -1.0); // Tone 1 has no low-pass (issue #70): only the halfbands
        if (hz <= 18000.0) {
            CHECK(db(std::abs(h)) == Catch::Approx(0.0).margin(0.2)); // flat within 0.2 dB to 18 kHz
        }
        if (hz <= 1000.0) {
            CHECK(delay == Catch::Approx(4.02).margin(0.1)); // 0.08 ms at 48 kHz, flat at low frequencies
            CHECK(db(mix) > -1.0);
        }
    }
}

TEST_CASE("distortion: parameters, names and registration", "[fx][distortion]")
{
    CHECK(pun::engine::valid_effect_type(EffectType::distortion));
    CHECK(std::string(pun::engine::effect_type_name(EffectType::distortion)) == "DISTORTION");
    auto made = pun::engine::make_effect(EffectType::distortion);
    REQUIRE(made != nullptr);
    CHECK(dynamic_cast<D*>(made.get()) != nullptr);
    const auto p = pun::engine::default_effect_params(EffectType::distortion);
    CHECK(p.values[D::drive] == 12.0f);
    CHECK(p.values[D::tone] == 0.8f);
    CHECK(p.values[D::type] == static_cast<float>(D::soft));
    CHECK(p.values[D::auto_gain] == 1.0f); // on by default (ADR 0060)
    CHECK(p.values[D::output] == 0.0f);
    CHECK(std::string(D::type_name(D::soft)) == "SOFT");
    CHECK(std::string(D::type_name(D::hard)) == "HARD");
    CHECK(std::string(D::type_name(D::fold)) == "FOLD");
    CHECK(std::string(D::type_name(3)) == "?");

    // Out of range: clamped; NaN keeps the default. A DC of 0.01 through
    // HARD, Auto Gain off, shows Drive and Output.
    const auto settle = [](EffectParams q) {
        auto e = prepared(q);
        std::vector<float> l(4800, 0.01f);
        std::vector<float> r(4800, 0.01f);
        run(*e, l, r);
        return static_cast<double>(l.back());
    };
    CHECK(settle(params(-10.0f, D::hard, false)) == Catch::Approx(0.01).margin(1e-6)); // drive 0 dB
    CHECK(settle(params(100.0f, D::hard, false)) == Catch::Approx(1.0).margin(1e-4));  // 48 dB: 2.5, clipped
    CHECK(settle(params(46.0f, 7, false)) == Catch::Approx(D::shape(D::fold, 0.01f * std::pow(10.0f, 2.3f))).margin(1e-4)); // type 7: FOLD
    CHECK(settle(params(0.0f, D::hard, false, 1.0f, 40.0f)) == Catch::Approx(0.01 * std::pow(10.0, 0.6)).margin(1e-5));
    CHECK(settle(params(0.0f, D::hard, false, 1.0f, -90.0f)) == Catch::Approx(0.01 * std::pow(10.0, -1.2)).margin(1e-6));
    auto nan = params(std::nanf(""), D::hard, false, 1.0f, std::nanf(""));
    CHECK(settle(nan) == Catch::Approx(0.01 * std::pow(10.0, 0.6)).margin(1e-5)); // drive 12 dB, output 0 dB
}

TEST_CASE("distortion: Drive, Type, Output and Auto Gain moves don't click", "[fx][distortion]")
{
    // A 220 Hz sine at -6 dBFS: steady, its largest step per frame is
    // bounded by the shaped wave's own; a change never steps further than
    // the larger of the two settings' steady steps.
    const auto in = sine(220.0, 0.5f, 48000);
    const auto steady_jump = [&](const EffectParams& q) {
        auto e = prepared(q);
        auto l = in;
        auto r = in;
        run(*e, l, r);
        return max_jump(l, 4800, 48000);
    };
    struct Move {
        EffectParams from;
        EffectParams to;
    };
    const Move moves[] = {
        {params(0.0f, D::soft, false), params(36.0f, D::soft, false)},  // Drive jump
        {params(24.0f, D::soft, true), params(24.0f, D::fold, true)},   // Type
        {params(24.0f, D::fold, true), params(24.0f, D::hard, true)},   // Type
        {params(12.0f, D::hard, true, 1.0f, -24.0f), params(12.0f, D::hard, true, 1.0f, 12.0f)}, // Output
        {params(36.0f, D::hard, false), params(36.0f, D::hard, true)},  // Auto Gain on
        {params(12.0f, D::soft, true, 0.0f), params(12.0f, D::soft, true, 1.0f)}, // Tone
        {params(12.0f, D::soft, true, 0.9f), params(12.0f, D::soft, true, 1.0f)}, // Tone to the top
        {params(12.0f, D::soft, true, 1.0f), params(12.0f, D::soft, true, 0.95f)}, // and back below the blend
    };
    for (std::size_t m = 0; m < std::size(moves); ++m) {
        const float allowed = 1.05f * std::max(steady_jump(moves[m].from), steady_jump(moves[m].to));
        auto e = prepared(moves[m].from);
        auto l = in;
        auto r = in;
        const std::size_t change = 24000 + 37; // inside a cycle, not on a zero crossing
        std::size_t at = 0;
        for (; at < l.size(); at += block) {
            if (at >= change - change % block && at < change - change % block + block) {
                e->set_params(moves[m].to);
            }
            const auto nf = static_cast<std::uint32_t>(std::min<std::size_t>(block, l.size() - at));
            e->process(l.data() + at, r.data() + at, nf);
        }
        CAPTURE(m, allowed);
        CHECK(max_jump(l, 4800, 48000) <= allowed);
    }
}

TEST_CASE("distortion: a Tone sweep to the top and back doesn't click", "[fx][distortion]")
{
    // Issue #70: Tone swept from 0.8 to 1 and back over 2 s, a block at a
    // time (as a knob does), on a 3 kHz sine at -6 dBFS, Drive 0, HARD
    // (linear here), Auto Gain off. A click is a second difference well
    // above the sine's own (which is largest at Tone 1, unfiltered).
    const double hz = 3000.0;
    const auto in = sine(hz, 0.5f, 4 * 48000);
    const float own = 0.5f * static_cast<float>(std::pow(2.0 * pi * hz / rate, 2.0));
    auto e = prepared(params(0.0f, D::hard, false, 0.8f));
    auto l = in;
    auto r = in;
    const std::size_t sweep = 48000; // frames each way
    const std::size_t from = 48000;
    for (std::size_t at = 0; at < l.size(); at += block) {
        float t = 0.8f;
        if (at >= from && at < from + 2 * sweep) {
            const float u = static_cast<float>(at - from) / static_cast<float>(sweep);
            t = 0.8f + 0.2f * (u <= 1.0f ? u : 2.0f - u);
        }
        e->set_params(params(0.0f, D::hard, false, t));
        const auto nf = static_cast<std::uint32_t>(std::min<std::size_t>(block, l.size() - at));
        e->process(l.data() + at, r.data() + at, nf);
    }
    float bend = 0.0f;
    float step = 0.0f; // the largest change in the second difference: a kink
    for (std::size_t i = from - 4800; i < from + 2 * sweep + 4800; ++i) {
        const float d2 = l[i] - 2.0f * l[i - 1] + l[i - 2];
        const float d2p = l[i - 1] - 2.0f * l[i - 2] + l[i - 3];
        bend = std::max(bend, std::fabs(d2));
        step = std::max(step, std::fabs(d2 - d2p));
    }
    const float own_step = own * static_cast<float>(2.0 * std::sin(pi * hz / rate));
    std::printf("distortion Tone sweep 0.8 -> 1 -> 0.8: largest second difference %.5f (the sine's %.5f), "
                "its largest step %.5f (the sine's %.5f)\n",
                static_cast<double>(bend), static_cast<double>(own), static_cast<double>(step),
                static_cast<double>(own_step));
    CHECK(bend <= 1.02f * own);
    CHECK(step <= 1.05f * own_step);
}

TEST_CASE("distortion: copy_state_from continues identically", "[fx][distortion]")
{
    const auto q = params(30.0f, D::fold, true, 0.6f);
    auto a = prepared(q);
    auto b = prepared(q);
    const auto in = sine(330.0, 0.3f, 9600);
    auto l = in;
    auto r = in;
    run(*a, l, r);
    b->copy_state_from(*a);
    CHECK(b->auto_gain_value() == a->auto_gain_value());
    auto la = sine(450.0, 0.2f, 4800);
    auto ra = la;
    auto lb = la;
    auto rb = la;
    run(*a, la, ra);
    run(*b, lb, rb);
    CHECK(la == lb);
    CHECK(ra == rb);
    // reset() clears it: silence in, silence out at once.
    a->reset();
    std::vector<float> z(block, 0.0f);
    auto z2 = z;
    a->process(z.data(), z2.data(), block);
    CHECK(*std::max_element(z.begin(), z.end()) == 0.0f);
    CHECK(a->tail_frames() == 240);
}

TEST_CASE("distortion: in a track's chain, with Mix", "[fx][distortion][engine]")
{
    auto engine = std::make_unique<Engine>(manual_config());
    engine->set_master_limit_on(false); // timing / bit-exact MAIN: no limiter delay (issue #51)
    engine->prepare(rate, block);
    engine->publish(0, pun::test::sampler_snapshot(pun::test::dc_sample(0.05f, 480000), 60,
                                                   pun::test::instant_envelope()));
    REQUIRE(engine->push_command(Command::make_note_on(60, 1.0f, 0, 0)));
    std::vector<float> l;
    std::vector<float> r;
    render(*engine, l, r);
    const float dry = l[block / 2];
    REQUIRE(dry > 0.0f);

    REQUIRE(engine->set_track_fx(0, 0, EffectType::distortion));
    const auto set = [&](std::size_t index, float v) { REQUIRE(engine->set_track_fx_param(0, 0, index, v)); };
    set(D::type, static_cast<float>(D::hard));
    set(D::drive, 36.0f);
    set(D::auto_gain, 0.0f);
    CHECK(engine->track_fx(0).slots[0].params.values[D::drive] == 36.0f);
    for (int b = 0; b < 40; ++b) {
        render(*engine, l, r);
    }
    const float wet = l[block / 2];
    CHECK(wet / dry == Catch::Approx(1.0f / dry).epsilon(1e-3)); // clipped at 1, whatever the level

    // Mix 0.5: half dry, half clipped.
    REQUIRE(engine->set_track_fx_mix(0, 0, 0.5f));
    for (int b = 0; b < 12; ++b) {
        render(*engine, l, r);
    }
    CHECK(l[block / 2] == Catch::Approx(0.5f * dry + 0.5f).epsilon(1e-3));

    // Auto Gain on: back to the dry level (a DC: its RMS is its value).
    REQUIRE(engine->set_track_fx_mix(0, 0, 1.0f));
    set(D::auto_gain, 1.0f);
    for (int b = 0; b < 400; ++b) {
        render(*engine, l, r);
    }
    CHECK(l[block / 2] == Catch::Approx(dry).epsilon(1e-2));
}

// ---- the phase-matched dry (issue #63) ----

namespace {

constexpr std::uint32_t fade = 960; // 20 ms at 48 kHz (EngineConfig::fx_fade_ms)

// A chain with one distortion in slot 0 (Drive 0, Tone open, Auto Gain on,
// as the issue measures it).
struct DistChain {
    pun::engine::FxChain chain;
    pun::engine::FxScratch scratch;

    explicit DistChain(float mix)
    {
        chain.prepare(rate, block, fade);
        scratch.prepare(block);
        add(mix);
    }
    void add(float mix)
    {
        REQUIRE(chain.set(0, EffectType::distortion));
        REQUIRE(chain.set_param(0, D::drive, 0.0f));
        REQUIRE(chain.set_param(0, D::tone, 1.0f));
        REQUIRE(chain.set_mix(0, mix));
    }
    // Runs the signal through, in place, a block at a time; `at_block` is
    // called before each block with its index.
    template <typename F>
    void run(std::vector<float>& l, std::vector<float>& r, F&& at_block)
    {
        for (std::size_t at = 0, b = 0; at < l.size(); at += block, ++b) {
            at_block(b);
            const auto n = static_cast<std::uint32_t>(std::min<std::size_t>(block, l.size() - at));
            chain.process(l.data() + at, r.data() + at, n, true, scratch);
        }
    }
    void run(std::vector<float>& l, std::vector<float>& r)
    {
        run(l, r, [](std::size_t) {});
    }
};

// The largest second difference: a smooth signal's is small, a step's
// (a click) is the step.
float max_bend(const std::vector<float>& s, std::size_t from, std::size_t to)
{
    float m = 0.0f;
    for (std::size_t i = from + 2; i < to; ++i) {
        m = std::max(m, std::fabs(s[i] - 2.0f * s[i - 1] + s[i - 2]));
    }
    return m;
}

} // namespace

TEST_CASE("distortion: a partial Mix blends against a phase-matched dry and doesn't comb",
          "[fx][distortion][mix]")
{
    // Only effects with phase shift have a dry path.
    CHECK(D{}.has_dry_path());
    CHECK_FALSE(pun::engine::TremoloEffect{}.has_dry_path());
    CHECK_FALSE(pun::engine::PassThroughEffect{}.has_dry_path());

    // Sines at -40 dBFS (the curve's linear part), each a whole number of
    // cycles in the 12000 measured frames; Drive 0, Tone open, Auto Gain on.
    // Mix 1 is the wet path's own response; the plain-dry blend (what the
    // chain did before) is 0.5 (dry + wet).
    std::printf("distortion, Drive 0, Tone open: Mix 0.5 with the matched dry (and with the plain dry):\n");
    double worst = 0.0;
    double worst_plain = 0.0;
    for (const double hz : {20.0, 52.0, 100.0, 200.0, 500.0, 1000.0, 2000.0, 3000.0, 4000.0, 5000.0, 5700.0, 6000.0,
                            8000.0, 10000.0, 12000.0, 14000.0, 15000.0, 16000.0, 17000.0, 18000.0}) {
        const auto in = sine(hz, 0.01f, 36000);
        const auto ref = tone_at(in, hz, 12000);
        const auto response = [&](float mix) {
            DistChain c(mix);
            auto l = in;
            auto r = in;
            c.run(l, r);
            CHECK(l == r);
            return tone_at(l, hz, 12000) / ref;
        };
        const auto half = response(0.5f);
        const auto wet = response(1.0f);
        const double half_db = db(std::abs(half));
        const double plain_db = db(std::abs(0.5 * (1.0 + wet)));
        // Without a comb, the blend lies between its two ends: within
        // 0.5 dB of their average all the way. With Tone 1 open (no
        // low-pass, issue #70) the wet side is flat too, so the blend is
        // flat within 0.5 dB from 20 Hz to 18 kHz.
        const double ends_db = db(0.5 * (1.0 + std::abs(wet)));
        std::printf("  %6.0f Hz: %+6.2f dB (plain %+7.2f dB); Mix 1 %+6.2f dB\n", hz, half_db, plain_db,
                    db(std::abs(wet)));
        CAPTURE(hz, half_db, ends_db);
        CHECK(half_db == Catch::Approx(ends_db).margin(0.5));
        CHECK(half_db == Catch::Approx(0.0).margin(0.5));
        worst = std::max(worst, std::fabs(half_db));
        worst_plain = std::max(worst_plain, std::fabs(plain_db));
    }
    std::printf("  worst 20 Hz..18 kHz: %.2f dB from 0 (plain dry: %.2f dB)\n", worst, worst_plain);
    CHECK(worst <= 0.5);
    CHECK(worst_plain > 20.0); // the comb it replaces
}

TEST_CASE("distortion: the dry path leaves the wet output exactly as it was", "[fx][distortion][mix]")
{
    // Mix 1 unchanged: process_with_dry's wet output is process()'s, bit
    // for bit, also when the dry path starts and stops between blocks.
    const auto p = params(24.0f, D::fold, true, 0.7f);
    auto a = prepared(p);
    auto b = prepared(p);
    auto la = sine(330.0, 0.4f, 9600);
    auto ra = sine(331.0, 0.3f, 9600);
    auto lb = la;
    auto rb = ra;
    std::vector<float> dl(block);
    std::vector<float> dr(block);
    for (std::size_t at = 0, k = 0; at < la.size(); at += block, ++k) {
        a->process(la.data() + at, ra.data() + at, block);
        if (k % 5 < 3) {
            std::copy_n(lb.data() + at, block, dl.data());
            std::copy_n(rb.data() + at, block, dr.data());
            b->process_with_dry(lb.data() + at, rb.data() + at, dl.data(), dr.data(), block);
        } else {
            b->process(lb.data() + at, rb.data() + at, block);
        }
    }
    CHECK(la == lb);
    CHECK(ra == rb);

    // The dry path is the wet path's linear part: at Drive 0, Tone open
    // (no low-pass since issue #70) and a small signal, the matched dry is
    // the wet output.
    auto e = prepared(params(0.0f, D::hard, false, 1.0f));
    auto l = sine(5000.0, 0.01f, 4800);
    auto r = l;
    auto ml = l;
    auto mr = l;
    for (std::size_t at = 0; at < l.size(); at += block) {
        const auto n = static_cast<std::uint32_t>(std::min<std::size_t>(block, l.size() - at));
        e->process_with_dry(l.data() + at, r.data() + at, ml.data() + at, mr.data() + at, n);
    }
    const auto wet = tone_at(l, 5000.0, 2400);
    const auto dry = tone_at(ml, 5000.0, 2400);
    std::printf("distortion at 5 kHz, wet / matched dry: %+.3f dB, %.3f rad\n", db(std::abs(wet / dry)),
                std::arg(wet / dry));
    CHECK(std::abs(wet / dry) == Catch::Approx(1.0).margin(0.001));
    CHECK(std::fabs(std::arg(wet / dry)) < 0.001); // radians: the same phase, not 4 frames apart (0.54 rad)
}

TEST_CASE("distortion: the chain's dry crossfades where the unit starts and stops", "[fx][distortion][mix]")
{
    // A 200 Hz sine at -6 dBFS through a chain while the distortion (Drive
    // 0) is added, its Mix moved, turned OFF and ON, bypassed and removed.
    // Switching from the plain dry to the matched one (4 frames later)
    // would step by about 0.05; every change keeps the signal smooth.
    DistChain c(0.5f);
    REQUIRE(c.chain.remove(0));
    constexpr std::size_t seg = 40; // blocks per step (5120 frames, past the 20 ms fade)
    const auto in = sine(200.0, 0.5f, seg * block * 11);
    auto l = in;
    auto r = in;
    c.run(l, r, [&](std::size_t b) {
        if (b % seg != 0) {
            return;
        }
        switch (b / seg) {
        case 1: c.add(0.5f); break;                       // add at Mix 0.5
        case 2: REQUIRE(c.chain.set_mix(0, 1.0f)); break; // fully wet: no dry path
        case 3: REQUIRE(c.chain.set_mix(0, 0.5f)); break; // the dry path starts again
        case 4: REQUIRE(c.chain.set_mix(0, 0.0f)); break; // fully dry: back to the plain dry
        case 5: REQUIRE(c.chain.set_mix(0, 0.5f)); break;
        case 6: REQUIRE(c.chain.set_on(0, false)); break;
        case 7: REQUIRE(c.chain.set_on(0, true)); break;
        case 8: c.chain.set_bypass(true); break;
        case 9: c.chain.set_bypass(false); break;
        case 10: REQUIRE(c.chain.remove(0)); break;
        default: break;
        }
    });
    const float steady = max_bend(in, 0, in.size());
    std::printf("distortion dry crossfades: the sine's own second difference %.5f; per step:", steady);
    for (std::size_t s = 1; s < 11; ++s) {
        const std::size_t from = s * seg * block - 2;
        const float bend = max_bend(l, from, from + 2 * fade);
        std::printf(" %.5f", bend);
        CAPTURE(s, bend);
        if (s == 1 || s == 7) {
            // Added / turned ON: the wet path starts from silence, and its
            // own first frames bend this much at a w of 0.004 (as before
            // the matched dry: 0.0015 either way).
            CHECK(bend < 0.002f);
        } else {
            CHECK(bend < 2.0f * steady); // as smooth as the sine
        }
    }
    std::printf("\n");
    // Settled: Mix 0, OFF, BYPASS and removed are the input exactly.
    const auto exact = [&](std::size_t s) {
        const auto from = static_cast<std::ptrdiff_t>((s + 1) * seg * block - block);
        return std::equal(l.begin() + from, l.begin() + from + block, in.begin() + from);
    };
    CHECK(exact(4));
    CHECK(exact(6));
    CHECK(exact(8));
    CHECK(exact(10));
    CHECK_FALSE(exact(5)); // Mix 0.5 is not
    CHECK(l == r);
}

TEST_CASE("distortion: running in every slot doesn't allocate or lock on the audio thread",
          "[fx][distortion][engine][realtime][rt-guard]")
{
    if constexpr (pun::engine::audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        EngineConfig config = manual_config();
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        engine.prepare(rate, block);
        for (std::size_t t = 0; t < engine.track_count(); ++t) {
            engine.publish(t, pun::test::sampler_snapshot(pun::test::dc_sample(0.02f, 96000), 60,
                                                          pun::test::instant_envelope()));
            REQUIRE(engine.push_command(Command::make_note_on(60, 1.0f, 0, static_cast<std::uint8_t>(t))));
            for (std::size_t s = 0; s < 4; ++s) {
                REQUIRE(engine.set_track_fx(t, s, EffectType::distortion));
            }
        }
        std::vector<float> l;
        std::vector<float> r;
        for (int round = 0; round < 40; ++round) {
            for (std::size_t t = 0; t < engine.track_count(); ++t) {
                const auto k = static_cast<std::size_t>(round * 5 + static_cast<int>(t) * 3);
                (void)engine.set_track_fx_param(t, k % 4, k % 5, static_cast<float>(k % 40));
                // Mix 0, 0.5 and 1 (issue #63: the matched dry starts and stops).
                (void)engine.set_track_fx_mix(t, (k + 1) % 4, static_cast<float>(k % 3) * 0.5f);
                if (k % 7 == 0) {
                    (void)engine.move_track_fx(t, k % 3, 1);
                }
            }
            for (int b = 0; b < 3; ++b) {
                render(engine, l, r);
                for (const float v : l) {
                    REQUIRE(std::isfinite(v));
                }
            }
        }
        CHECK(log.total() == 0);
    } else {
        SUCCEED("guard compiled out in release builds");
    }
}
