// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// FILTER (issue #46, ADR 0060): the track filter effect. Mode LP / HP / BP /
// NOTCH, Cutoff, Reso, Slope 12 or 24 dB, and the chain's Mix.
//
// Measured here: the -3 dB points and slopes of every mode and slope, the
// resonance peaks, stability at maximum resonance with the cutoff thrown
// around, zipper noise on a sweep (against the same filter with its
// coefficients stepped per block), a partial Mix against the matched dry
// and the plain dry, parameters, state copy, and the effect in a track's
// chain under the audio-thread guard. The numbers are printed for the ADR.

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
using pun::engine::EffectParams;
using pun::engine::EffectType;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::Event;
using pun::engine::FilterEffect;

namespace {

using F = FilterEffect;
constexpr double rate = 48000.0;
constexpr std::uint32_t block = 128;
constexpr double pi = 3.14159265358979323846;

EffectParams params(int mode, float cutoff_hz, float reso = 0.0f, int slope = F::db12)
{
    EffectParams p = pun::engine::default_effect_params(EffectType::filter);
    p.values[F::mode] = static_cast<float>(mode);
    p.values[F::cutoff] = cutoff_hz;
    p.values[F::reso] = reso;
    p.values[F::slope] = static_cast<float>(slope);
    return p;
}

std::unique_ptr<F> prepared(const EffectParams& p, double sample_rate = rate)
{
    auto e = std::make_unique<F>();
    e->prepare(sample_rate, block);
    e->set_params(p);
    return e;
}

// Runs `e` over the signal in blocks, in place.
void run(F& e, std::vector<float>& l, std::vector<float>& r)
{
    for (std::size_t at = 0; at < l.size(); at += block) {
        const auto n = static_cast<std::uint32_t>(std::min<std::size_t>(block, l.size() - at));
        e.process(l.data() + at, r.data() + at, n);
    }
}

double db(double ratio)
{
    return 20.0 * std::log10(ratio);
}

// The settled filter's impulse response (left; the right gets the same),
// and its matched dry's.
struct Impulse {
    std::vector<float> wet;
    std::vector<float> dry;
    double sample_rate = rate;

    // H at `hz`: the DFT of the response at that frequency (exact for an
    // LTI filter whose response has decayed within the length).
    [[nodiscard]] static std::complex<double> at(const std::vector<float>& h, double hz, double sr)
    {
        std::complex<double> acc;
        const double w = 2.0 * pi * hz / sr;
        for (std::size_t i = 0; i < h.size(); ++i) {
            const double ph = w * static_cast<double>(i);
            acc += static_cast<double>(h[i]) * std::complex<double>(std::cos(ph), -std::sin(ph));
        }
        return acc;
    }
    [[nodiscard]] std::complex<double> wet_at(double hz) const { return at(wet, hz, sample_rate); }
    [[nodiscard]] std::complex<double> dry_at(double hz) const { return at(dry, hz, sample_rate); }
    [[nodiscard]] double db_at(double hz) const { return db(std::abs(wet_at(hz))); }
};

Impulse impulse(const EffectParams& p, std::size_t frames = 32768, double sample_rate = rate)
{
    auto e = prepared(p, sample_rate);
    Impulse out;
    out.sample_rate = sample_rate;
    out.wet.assign(frames, 0.0f);
    out.wet[0] = 1.0f;
    out.dry = out.wet;
    std::vector<float> r = out.wet;
    std::vector<float> dr = out.wet;
    for (std::size_t at = 0; at < frames; at += block) {
        const auto n = static_cast<std::uint32_t>(std::min<std::size_t>(block, frames - at));
        e->process_with_dry(out.wet.data() + at, r.data() + at, out.dry.data() + at, dr.data() + at, n);
    }
    REQUIRE(out.wet == r);
    REQUIRE(out.dry == dr);
    return out;
}

// The digital frequency of an analog (pre-warped) frequency `w`, relative
// to the cutoff.
double warped_hz(double cutoff_hz, double w, double sample_rate = rate)
{
    return std::atan(w * std::tan(pi * cutoff_hz / sample_rate)) * sample_rate / pi;
}

std::vector<float> sine(double hz, float amplitude, std::size_t frames)
{
    std::vector<float> s(frames);
    for (std::size_t i = 0; i < frames; ++i) {
        s[i] = amplitude * static_cast<float>(std::sin(2.0 * pi * hz * static_cast<double>(i) / rate));
    }
    return s;
}

// The largest step from one frame to the next: a click adds to it.
float max_jump(const std::vector<float>& s, std::size_t from, std::size_t to)
{
    float m = 0.0f;
    for (std::size_t i = from + 1; i < to; ++i) {
        m = std::max(m, std::fabs(s[i] - s[i - 1]));
    }
    return m;
}

// The largest fourth difference: a smooth signal's is small; a step in a
// coefficient (zipper) puts a step into the output's slope, which shows.
double max_fourth(const std::vector<float>& s, std::size_t from, std::size_t to)
{
    double m = 0.0;
    for (std::size_t i = from + 4; i < to; ++i) {
        const double d = static_cast<double>(s[i]) - 4.0 * s[i - 1] + 6.0 * s[i - 2] - 4.0 * s[i - 3] + s[i - 4];
        m = std::max(m, std::fabs(d));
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

TEST_CASE("track filter: -3 dB points of LP and HP at 12 and 24 dB", "[fx][filter]")
{
    // Reso 0 is Butterworth at either slope (2-pole Q 0.707; 4-pole as Q
    // 0.541 and 1.307), -3.01 dB at the cutoff.
    std::printf("track filter, reso 0, level at the cutoff (dB):\n");
    double worst = 0.0;
    for (const double sr : {44100.0, 48000.0, 96000.0}) {
        for (const double fc : {100.0, 1000.0, 5000.0, 12000.0}) {
            std::printf("  %5.1f kHz, %5.0f Hz:", sr / 1000.0, fc);
            for (const int slope : {F::db12, F::db24}) {
                for (const int mode : {F::low_pass, F::high_pass}) {
                    const auto h = impulse(params(mode, static_cast<float>(fc), 0.0f, slope), 32768, sr);
                    const double at = h.db_at(fc);
                    std::printf(" %s%d %+.3f", F::mode_name(mode), slope == F::db12 ? 12 : 24, at);
                    CAPTURE(sr, fc, mode, slope);
                    CHECK(at == Catch::Approx(-3.0103).margin(0.05));
                    worst = std::max(worst, std::fabs(at + 3.0103));
                    // Butterworth around it: |H|^2 = 1 / (1 + w^2n), w the
                    // pre-warped frequency over the cutoff's (HP: 1 / w).
                    const int order = slope == F::db12 ? 2 : 4;
                    for (const double ratio : {0.25, 0.5, 2.0, 4.0}) {
                        const double f = fc * ratio;
                        if (f >= 0.45 * sr) {
                            continue;
                        }
                        double w = std::tan(pi * f / sr) / std::tan(pi * fc / sr);
                        w = mode == F::low_pass ? w : 1.0 / w;
                        const double expect = -10.0 * std::log10(1.0 + std::pow(w, 2 * order));
                        CAPTURE(ratio);
                        CHECK(h.db_at(f) == Catch::Approx(expect).margin(0.01));
                    }
                }
            }
            std::printf("\n");
        }
    }
    std::printf("  worst: %.3f dB from -3.01\n", worst);
}

TEST_CASE("track filter: slopes per octave", "[fx][filter]")
{
    // Far from the cutoff a 2-pole LP / HP falls 12 dB per octave and a
    // 4-pole 24; a 2-pole BP's skirts 6, the 24 dB BP's 12. Measured an
    // octave pair 3-4 octaves out, below the warping near Nyquist.
    std::printf("track filter, slope per octave (dB):\n");
    struct Case {
        int mode;
        int slope;
        double fc;
        double f1; // the octave measured: f1 -> 2 f1 (LP, BP above) or f1 -> f1 / 2
        bool up;
        double expect;
    };
    const Case cases[] = {
        {F::low_pass, F::db12, 100.0, 800.0, true, -12.0},    {F::low_pass, F::db24, 100.0, 800.0, true, -24.0},
        {F::high_pass, F::db12, 8000.0, 1000.0, false, -12.0}, {F::high_pass, F::db24, 8000.0, 1000.0, false, -24.0},
        {F::band_pass, F::db12, 100.0, 1600.0, true, -6.0},   {F::band_pass, F::db24, 100.0, 1600.0, true, -12.0},
        {F::band_pass, F::db12, 1000.0, 125.0, false, -6.0},  {F::band_pass, F::db24, 1000.0, 125.0, false, -12.0},
    };
    for (const auto& c : cases) {
        const auto h = impulse(params(c.mode, static_cast<float>(c.fc), 0.0f, c.slope));
        const double f2 = c.up ? 2.0 * c.f1 : 0.5 * c.f1;
        const double per_octave = h.db_at(f2) - h.db_at(c.f1);
        std::printf("  %s %d dB at %.0f Hz, %.0f -> %.0f Hz: %+.2f dB\n", F::mode_name(c.mode),
                    c.slope == F::db12 ? 12 : 24, c.fc, c.f1, f2, per_octave);
        CAPTURE(c.mode, c.slope, c.f1, per_octave);
        CHECK(per_octave == Catch::Approx(c.expect).margin(0.4));
    }
}

TEST_CASE("track filter: BP and NOTCH centre and -3 dB edges", "[fx][filter]")
{
    // BP: 0 dB at the centre (k band), -3 dB where |w - 1/w| = k at 12 dB
    // (each stage -1.5 dB, |w - 1/w| = 0.6436 k, at 24 dB); NOTCH: -3 dB
    // where |w - 1/w| = k (1.5538 k at 24 dB), nothing at the centre. w is
    // the pre-warped frequency over the cutoff's.
    std::printf("track filter, BP / NOTCH at 1 kHz: centre, lower and upper -3 dB edges (dB):\n");
    for (const float reso : {0.0f, 0.5f}) {
        const double k = F::stage1_k(F::band_pass, F::db12, reso);
        for (const int slope : {F::db12, F::db24}) {
            for (const int mode : {F::band_pass, F::notch}) {
                const double x = mode == F::band_pass ? (slope == F::db12 ? 1.0 : std::sqrt(std::sqrt(2.0) - 1.0))
                                                      : (slope == F::db12 ? 1.0 : 1.0 / std::sqrt(std::sqrt(2.0) - 1.0));
                const double d = x * k; // w - 1/w = +-d
                const double w_hi = 0.5 * (d + std::sqrt(d * d + 4.0));
                const double w_lo = 1.0 / w_hi;
                const auto h = impulse(params(mode, 1000.0f, reso, slope));
                const double centre = h.db_at(1000.0);
                const double lo = h.db_at(warped_hz(1000.0, w_lo));
                const double hi = h.db_at(warped_hz(1000.0, w_hi));
                std::printf("  %-5s %d dB reso %.1f: centre %+8.2f, %6.0f Hz %+.3f, %6.0f Hz %+.3f\n",
                            F::mode_name(mode), slope == F::db12 ? 12 : 24, static_cast<double>(reso), centre,
                            warped_hz(1000.0, w_lo), lo, warped_hz(1000.0, w_hi), hi);
                CAPTURE(mode, slope, reso);
                if (mode == F::band_pass) {
                    CHECK(centre == Catch::Approx(0.0).margin(0.01));
                } else {
                    CHECK(centre < -80.0);
                }
                CHECK(lo == Catch::Approx(-3.0103).margin(0.05));
                CHECK(hi == Catch::Approx(-3.0103).margin(0.05));
            }
        }
    }
}

TEST_CASE("track filter: resonance peaks at Q", "[fx][filter]")
{
    // At the cutoff a 2-pole LP / HP is Q; the 4-pole is 0.541 x stage 2's
    // Q (1.307 to 25). No gain compensation (as the voice filter, ADR 0057).
    std::printf("track filter, level at the 1 kHz cutoff by reso (dB):\n");
    for (const float reso : {0.25f, 0.5f, 0.75f, 1.0f}) {
        const double q12 = 1.0 / F::stage1_k(F::low_pass, F::db12, reso);
        const double q24 = 1.0 / F::stage1_k(F::low_pass, F::db24, reso) / F::stage2_k(F::low_pass, F::db24, reso);
        std::printf("  reso %.2f:", static_cast<double>(reso));
        for (const int slope : {F::db12, F::db24}) {
            for (const int mode : {F::low_pass, F::high_pass}) {
                const auto h = impulse(params(mode, 1000.0f, reso, slope), 65536);
                const double at = h.db_at(1000.0);
                const double expect = db(slope == F::db12 ? q12 : q24);
                std::printf(" %s%d %+.2f (%+.2f)", F::mode_name(mode), slope == F::db12 ? 12 : 24, at, expect);
                CAPTURE(reso, mode, slope);
                CHECK(at == Catch::Approx(expect).margin(0.05));
            }
        }
        std::printf("\n");
    }
    CHECK(1.0 / F::stage1_k(F::low_pass, F::db12, 1.0) == Catch::Approx(25.0));
    CHECK(1.0 / F::stage2_k(F::low_pass, F::db24, 1.0) == Catch::Approx(25.0));
    CHECK(1.0 / F::stage2_k(F::low_pass, F::db24, 0.0) == Catch::Approx(1.3066).margin(1e-4));
}

TEST_CASE("track filter: stable at maximum resonance with the cutoff thrown around", "[fx][filter]")
{
    // White noise at full scale, reso 1, every mode and slope; the cutoff
    // jumps anywhere in 20 Hz..20 kHz every block, and the mode and slope
    // flip now and then. The output stays finite and bounded, and falls
    // silent within tail_frames() once the input stops.
    std::mt19937 rng(46);
    std::uniform_real_distribution<float> noise(-1.0f, 1.0f);
    std::uniform_real_distribution<float> octave(0.0f, 1.0f);
    std::printf("track filter, reso 1, cutoff thrown every block: peak output, tail:\n");
    for (const int slope : {F::db12, F::db24}) {
        for (int mode = 0; mode < F::mode_count; ++mode) {
            auto e = prepared(params(mode, 1000.0f, 1.0f, slope));
            float peak = 0.0f;
            std::vector<float> l(block);
            std::vector<float> r(block);
            bool finite = true;
            for (int b = 0; b < 1500; ++b) {
                auto p = params(mode, 20.0f * std::pow(1000.0f, octave(rng)), 1.0f, slope);
                if (b % 97 == 96) {
                    p.values[F::slope] = static_cast<float>(1 - slope);
                }
                if (b % 61 == 60) {
                    p.values[F::mode] = static_cast<float>((mode + 1) % F::mode_count);
                }
                e->set_params(p);
                for (std::uint32_t i = 0; i < block; ++i) {
                    l[i] = noise(rng);
                    r[i] = noise(rng);
                }
                e->process(l.data(), r.data(), block);
                for (std::uint32_t i = 0; i < block; ++i) {
                    finite = finite && std::isfinite(l[i]) && std::isfinite(r[i]);
                    peak = std::max({peak, std::fabs(l[i]), std::fabs(r[i])});
                }
            }
            // Silence in, at a low resonant cutoff (the longest ring).
            e->set_params(params(mode, 40.0f, 1.0f, slope));
            const std::uint32_t tail = e->tail_frames();
            float last = 0.0f;
            float after = 0.0f;
            for (std::uint32_t at = 0; at < tail + 4 * block; at += block) {
                std::fill(l.begin(), l.end(), 0.0f);
                std::fill(r.begin(), r.end(), 0.0f);
                e->process(l.data(), r.data(), block);
                for (std::uint32_t i = 0; i < block; ++i) {
                    finite = finite && std::isfinite(l[i]) && std::isfinite(r[i]);
                    (at + i < tail ? last : after) = std::max(at + i < tail ? last : after, std::fabs(l[i]));
                }
            }
            std::printf("  %-5s %d dB: peak %6.2f, tail %6u frames, after it %.2e\n", F::mode_name(mode),
                        slope == F::db12 ? 12 : 24, static_cast<double>(peak), tail, static_cast<double>(after));
            CAPTURE(mode, slope);
            CHECK(finite);
            CHECK(peak < 60.0f);
            CHECK(after < 1e-4f);
        }
    }
}

namespace {

// The same 2-pole TPT SVF, LP, with g and k computed at each block's start
// and held for the block: what a filter without smoothing does.
struct SteppedSvf {
    double a1 = 0.0;
    double a2 = 0.0;
    void run(float* x, std::uint32_t n, double hz, double k)
    {
        const double g = std::tan(pi * hz / rate);
        const double c1 = 1.0 / (1.0 + g * (g + k));
        const double c2 = g * c1;
        const double c3 = g * c2;
        for (std::uint32_t i = 0; i < n; ++i) {
            const double v3 = x[i] - a2;
            const double v1 = c1 * a1 + c2 * v3;
            const double v2 = a2 + c2 * a1 + c3 * v3;
            a1 = 2.0 * v1 - a1;
            a2 = 2.0 * v2 - a2;
            x[i] = static_cast<float>(v2);
        }
    }
};

} // namespace

TEST_CASE("track filter: no zipper noise on a sweep", "[fx][filter]")
{
    // A 220 Hz sine at -6 dBFS; the cutoff swept 300 Hz -> 6 kHz -> 300 Hz
    // over 2 s, set once per 128-frame block (as the chain does; modulation
    // later will too), reso 0.5. A coefficient that steps per block puts a
    // step into the output's slope there, which the fourth difference shows.
    constexpr std::size_t frames = 96000;
    const auto in = sine(220.0, 0.5f, frames);
    const auto cutoff_at = [](std::size_t b) {
        const double t = static_cast<double>(b * block) / static_cast<double>(frames); // 0..1
        const double up = t < 0.5 ? 2.0 * t : 2.0 - 2.0 * t;
        return 300.0 * std::pow(20.0, up);
    };
    const double steady = max_fourth(in, 0, frames);
    std::printf("track filter, sweep 300 Hz..6 kHz per block, reso 0.5: largest fourth difference "
                "(the sine's own %.2e):\n",
                steady);
    for (const int slope : {F::db12, F::db24}) {
        for (const int mode : {F::low_pass, F::high_pass, F::band_pass, F::notch}) {
            auto e = prepared(params(mode, static_cast<float>(cutoff_at(0)), 0.5f, slope));
            auto l = in;
            auto r = in;
            for (std::size_t at = 0, b = 0; at < frames; at += block, ++b) {
                e->set_params(params(mode, static_cast<float>(cutoff_at(b)), 0.5f, slope));
                e->process(l.data() + at, r.data() + at, block);
            }
            const double smooth = max_fourth(l, 2400, frames);
            std::printf("  %-5s %d dB: %.2e\n", F::mode_name(mode), slope == F::db12 ? 12 : 24, smooth);
            CAPTURE(mode, slope, smooth);
            CHECK(smooth < 2e-4);
            CHECK(l == r);
        }
    }
    // The same sweep through an SVF stepped per block (LP 12 dB).
    auto stepped = in;
    SteppedSvf svf;
    for (std::size_t at = 0, b = 0; at < frames; at += block, ++b) {
        svf.run(stepped.data() + at, block, cutoff_at(b), F::stage1_k(F::low_pass, F::db12, 0.5));
    }
    auto ours = in;
    auto ours_r = in;
    auto e = prepared(params(F::low_pass, static_cast<float>(cutoff_at(0)), 0.5f));
    for (std::size_t at = 0, b = 0; at < frames; at += block, ++b) {
        e->set_params(params(F::low_pass, static_cast<float>(cutoff_at(b)), 0.5f));
        e->process(ours.data() + at, ours_r.data() + at, block);
    }
    const double a = max_fourth(ours, 2400, frames);
    const double b = max_fourth(stepped, 2400, frames);
    std::printf("  LP 12 dB stepped per block: %.2e (%.0fx the smoothed)\n", b, b / a);
    CHECK(b > 10.0 * a);
}

TEST_CASE("track filter: mode, slope and reso changes don't click", "[fx][filter]")
{
    // A 200 Hz sine at -6 dBFS through a filter at 400 Hz while the mode,
    // slope and reso change every 5120 frames (the weights and k glide over
    // 5 ms). A click would step the output: its largest step from frame to
    // frame after a change stays within that of the settled output before
    // or after it.
    constexpr std::size_t seg = 40 * block;
    const auto in = sine(200.0, 0.5f, seg * 10);
    auto l = in;
    auto r = in;
    auto e = prepared(params(F::low_pass, 400.0f));
    const EffectParams steps[] = {
        params(F::high_pass, 400.0f),           params(F::high_pass, 400.0f, 0.0f, F::db24),
        params(F::band_pass, 400.0f, 0.0f, F::db24), params(F::notch, 400.0f, 0.0f, F::db24),
        params(F::notch, 400.0f),               params(F::low_pass, 400.0f),
        params(F::low_pass, 400.0f, 1.0f),      params(F::low_pass, 400.0f, 1.0f, F::db24),
        params(F::low_pass, 400.0f, 0.0f, F::db12),
    };
    for (std::size_t at = 0; at < in.size(); at += block) {
        if (at % seg == 0 && at > 0) {
            e->set_params(steps[at / seg - 1]);
        }
        e->process(l.data() + at, r.data() + at, block);
    }
    std::printf("track filter, mode / slope / reso changes: largest step in the 2048 frames after each change, "
                "against the settled output's before / after:\n");
    for (std::size_t s = 1; s < 10; ++s) {
        const float before = max_jump(l, s * seg - 1024, s * seg);
        const float after = max_jump(l, (s + 1) * seg - 1024, (s + 1) * seg);
        const float change = max_jump(l, s * seg - 1, s * seg + 2048);
        const double kink = max_fourth(l, s * seg - 4, s * seg + 2048);
        std::printf("  %zu: %.5f (%.5f / %.5f), fourth difference %.2e\n", s, static_cast<double>(change),
                    static_cast<double>(before), static_cast<double>(after), kink);
        CAPTURE(s, change, before, after, kink);
        if (s == 7 || s == 8) {
            // Into reso 1: the resonance builds up and rings at 400 Hz for a
            // while (narrowband, not a step), so the steps are larger. The
            // fourth difference, which a step would fill, stays as small as
            // at the other changes.
            CHECK(kink < 3e-3);
        } else {
            CHECK(change <= 1.1f * std::max(before, after));
            CHECK(kink < 3e-3);
        }
    }
    CHECK(l == r);
}

TEST_CASE("track filter: a partial Mix against the matched dry, and the plain dry", "[fx][filter][mix]")
{
    // At Mix 0.5 the chain plays 0.5 (dry + wet). Without a comb the blend
    // is 0.5 (1 + |H|) at every frequency: the dry and the wet in phase.
    // The error is the blend against that, in dB, at 120 frequencies from
    // 20 Hz to 20 kHz (cutoff 1 kHz). The plain dry cancels where the wet
    // is near 180 degrees and loud: a resonant LP's 1.4 x cutoff, a 24 dB
    // LP's cutoff.
    std::printf("track filter at 1 kHz, Mix 0.5: worst error against 0.5 (1 + |H|), matched dry / plain dry "
                "(dB), at:\n");
    for (const int slope : {F::db12, F::db24}) {
        for (int mode = 0; mode < F::mode_count; ++mode) {
            for (const float reso : {0.0f, 0.5f, 1.0f}) {
                const auto h = impulse(params(mode, 1000.0f, reso, slope), 32768);
                double worst_m = 0.0;
                double worst_p = 0.0;
                double at_m = 0.0;
                double at_p = 0.0;
                for (int i = 0; i < 120; ++i) {
                    const double hz = 20.0 * std::pow(1000.0, static_cast<double>(i) / 119.0);
                    const auto wet = h.wet_at(hz);
                    const auto dry = h.dry_at(hz);
                    const double ideal = 0.5 * (1.0 + std::abs(wet));
                    const double m = db(std::abs(0.5 * (dry + wet)) / ideal);
                    const double p = db(std::abs(0.5 * (1.0 + wet)) / ideal);
                    if (m < worst_m) {
                        worst_m = m;
                        at_m = hz;
                    }
                    if (p < worst_p) {
                        worst_p = p;
                        at_p = hz;
                    }
                    CHECK(std::abs(dry) == Catch::Approx(1.0).margin(1e-4)); // an all-pass
                }
                std::printf("  %-5s %d dB reso %.1f: %+7.2f at %5.0f Hz / %+7.2f at %5.0f Hz\n", F::mode_name(mode),
                            slope == F::db12 ? 12 : 24, static_cast<double>(reso), worst_m, at_m, worst_p, at_p);
                CAPTURE(mode, slope, reso, worst_m, worst_p);
                if (mode == F::low_pass || mode == F::high_pass) {
                    CHECK(worst_m >= worst_p - 0.01); // never worse than the plain dry
                    CHECK(worst_m > -2.5);
                    if (reso == 0.0f) {
                        CHECK(worst_m > -0.5);
                    }
                    if ((reso == 1.0f && slope == F::db12) || (reso == 0.0f && slope == F::db24)) {
                        CHECK(worst_p < -12.0); // the cancellation it replaces
                    }
                } else {
                    // BP / NOTCH keep the plain dry: their phase is 0 where
                    // they pass. The dry path is the input exactly.
                    CHECK(worst_m == worst_p);
                    CHECK(worst_m > -5.0);
                }
            }
        }
    }
    // BP / NOTCH: the dry path hands the input back bit-exact.
    const auto bp = impulse(params(F::band_pass, 1000.0f, 0.5f, F::db24), 1024);
    CHECK(bp.dry[0] == 1.0f);
    CHECK(std::all_of(bp.dry.begin() + 1, bp.dry.end(), [](float v) { return v == 0.0f; }));
}

TEST_CASE("track filter: the dry path leaves the wet output exactly as it was", "[fx][filter][mix]")
{
    // process_with_dry's wet output is process()'s, bit for bit, also when
    // the dry path starts and stops between blocks and the settings move.
    auto a = prepared(params(F::low_pass, 800.0f, 0.6f, F::db24));
    auto b = prepared(params(F::low_pass, 800.0f, 0.6f, F::db24));
    auto la = sine(330.0, 0.4f, 9600);
    auto ra = sine(331.0, 0.3f, 9600);
    auto lb = la;
    auto rb = ra;
    std::vector<float> dl(block);
    std::vector<float> dr(block);
    for (std::size_t at = 0, k = 0; at < la.size(); at += block, ++k) {
        const auto p = params(static_cast<int>(k / 20) % F::mode_count, 300.0f + 40.0f * static_cast<float>(k),
                              0.6f, static_cast<int>(k / 30) % 2);
        a->set_params(p);
        b->set_params(p);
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
}

namespace {

constexpr std::uint32_t fade = 960; // 20 ms at 48 kHz (EngineConfig::fx_fade_ms)

struct FilterChain {
    pun::engine::FxChain chain;
    pun::engine::FxScratch scratch;

    FilterChain(int mode, float cutoff_hz, float reso, int slope, float mix)
    {
        chain.prepare(rate, block, fade);
        scratch.prepare(block);
        REQUIRE(chain.set(0, EffectType::filter));
        REQUIRE(chain.set_param(0, F::mode, static_cast<float>(mode)));
        REQUIRE(chain.set_param(0, F::cutoff, cutoff_hz));
        REQUIRE(chain.set_param(0, F::reso, reso));
        REQUIRE(chain.set_param(0, F::slope, static_cast<float>(slope)));
        REQUIRE(chain.set_mix(0, mix));
    }
    void run(std::vector<float>& l, std::vector<float>& r)
    {
        for (std::size_t at = 0; at < l.size(); at += block) {
            const auto n = static_cast<std::uint32_t>(std::min<std::size_t>(block, l.size() - at));
            chain.process(l.data() + at, r.data() + at, n, true, scratch);
        }
    }
};

double level(const std::vector<float>& s, double hz, std::size_t n)
{
    std::complex<double> acc;
    const std::size_t from = s.size() - n;
    for (std::size_t i = from; i < s.size(); ++i) {
        const double ph = 2.0 * pi * hz * static_cast<double>(i) / rate;
        acc += static_cast<double>(s[i]) * std::complex<double>(std::cos(ph), -std::sin(ph));
    }
    return std::abs(acc) * 2.0 / static_cast<double>(n);
}

} // namespace

TEST_CASE("track filter: in a chain at Mix 0.5 the matched dry fills the cancellation", "[fx][filter][mix]")
{
    // LP 12 dB at 1 kHz, reso 1: |H| = 1 at 1.414 kHz (pre-warped), at
    // nearly 180 degrees, where the plain dry would cancel it. Through the
    // chain at Mix 0.5 the level there is near the ideal 1.
    const double hz = 1410.0;
    const auto in = sine(hz, 0.25f, 48000);
    FilterChain c(F::low_pass, 1000.0f, 1.0f, F::db12, 0.5f);
    auto l = in;
    auto r = in;
    c.run(l, r);
    const double half = level(l, hz, 9600) / 0.25;
    FilterChain w(F::low_pass, 1000.0f, 1.0f, F::db12, 1.0f);
    auto wl = in;
    auto wr = in;
    w.run(wl, wr);
    const double wet = level(wl, hz, 9600) / 0.25;
    std::printf("track filter LP 12 dB reso 1 at 1 kHz, %.0f Hz through the chain: Mix 1 %+.2f dB, Mix 0.5 %+.2f dB "
                "(ideal %+.2f dB)\n",
                hz, db(wet), db(half), db(0.5 * (1.0 + wet)));
    CHECK(db(half) == Catch::Approx(db(0.5 * (1.0 + wet))).margin(2.0));
    CHECK(l == r);
}

TEST_CASE("track filter: parameters, names and registration", "[fx][filter]")
{
    CHECK(pun::engine::valid_effect_type(EffectType::filter));
    CHECK(std::string(pun::engine::effect_type_name(EffectType::filter)) == "FILTER");
    auto made = pun::engine::make_effect(EffectType::filter);
    REQUIRE(made != nullptr);
    CHECK(dynamic_cast<F*>(made.get()) != nullptr);
    CHECK(made->has_dry_path());
    const auto p = pun::engine::default_effect_params(EffectType::filter);
    CHECK(p.values[F::mode] == static_cast<float>(F::low_pass));
    CHECK(p.values[F::cutoff] == 1000.0f);
    CHECK(p.values[F::reso] == 0.0f);
    CHECK(p.values[F::slope] == static_cast<float>(F::db12));
    CHECK(std::string(F::mode_name(F::low_pass)) == "LP");
    CHECK(std::string(F::mode_name(F::high_pass)) == "HP");
    CHECK(std::string(F::mode_name(F::band_pass)) == "BP");
    CHECK(std::string(F::mode_name(F::notch)) == "NOTCH");
    CHECK(std::string(F::mode_name(4)) == "?");

    // Out of range: clamped (the cutoff also to 0.49 x the rate); NaN keeps
    // the default. Read from where the response is -3 dB.
    CHECK(impulse(params(F::low_pass, 5.0f)).db_at(20.0) == Catch::Approx(-3.0103).margin(0.05));
    CHECK(impulse(params(F::high_pass, 90000.0f)).db_at(20000.0) == Catch::Approx(-3.0103).margin(0.05));
    CHECK(impulse(params(F::high_pass, 90000.0f), 32768, 32000.0).db_at(0.49 * 32000.0) ==
          Catch::Approx(-3.0103).margin(0.05));
    CHECK(impulse(params(9, 1000.0f)).db_at(1000.0) < -80.0); // mode 9: NOTCH
    CHECK(impulse(params(F::low_pass, 1000.0f, 0.0f, 5)).db_at(4000.0) ==
          Catch::Approx(impulse(params(F::low_pass, 1000.0f, 0.0f, F::db24)).db_at(4000.0)));
    auto nan = params(F::low_pass, std::nanf(""), std::nanf(""));
    nan.values[F::mode] = std::nanf("");
    nan.values[F::slope] = std::nanf("");
    const auto h = impulse(nan);
    CHECK(h.db_at(1000.0) == Catch::Approx(-3.0103).margin(0.05)); // LP 12 dB at 1 kHz, reso 0
    CHECK(h.db_at(4000.0) == Catch::Approx(impulse(params(F::low_pass, 1000.0f)).db_at(4000.0)));

    // Stage 2 runs only at 24 dB (or while a slope change glides).
    auto e = prepared(params(F::low_pass, 1000.0f));
    std::vector<float> l(block, 0.1f);
    std::vector<float> r(block, 0.1f);
    e->process(l.data(), r.data(), block);
    CHECK_FALSE(e->stage2_running());
    e->set_params(params(F::low_pass, 1000.0f, 0.0f, F::db24));
    e->process(l.data(), r.data(), block);
    CHECK(e->stage2_running());
    e->set_params(params(F::low_pass, 1000.0f));
    for (int b = 0; b < 40; ++b) {
        e->process(l.data(), r.data(), block);
    }
    CHECK_FALSE(e->stage2_running());

    // The tail: longest at a low cutoff and high resonance.
    auto t = prepared(params(F::low_pass, 20.0f, 1.0f));
    CHECK(t->tail_frames() > static_cast<std::uint32_t>(4.0 * rate)); // 5.3 s at Q 25, 20 Hz
    t->set_params(params(F::low_pass, 10000.0f, 0.0f));
    CHECK(t->tail_frames() < 400u);
}

TEST_CASE("track filter: copy_state_from continues identically", "[fx][filter]")
{
    auto a = prepared(params(F::band_pass, 600.0f, 0.7f, F::db24));
    auto l = sine(440.0, 0.5f, 4096);
    auto r = sine(445.0, 0.5f, 4096);
    std::vector<float> l1(l.begin(), l.begin() + 2048);
    std::vector<float> r1(r.begin(), r.begin() + 2048);
    run(*a, l1, r1);
    a->set_params(params(F::band_pass, 2000.0f, 0.7f, F::db24)); // mid-glide when copied
    std::vector<float> one(block);
    std::vector<float> two(block);
    std::copy_n(l.begin() + 2048, block, one.begin());
    std::copy_n(r.begin() + 2048, block, two.begin());
    a->process(one.data(), two.data(), block);

    F b;
    b.prepare(rate, block);
    b.set_params(params(F::band_pass, 2000.0f, 0.7f, F::db24));
    b.copy_state_from(*a);
    std::vector<float> la(l.begin() + 2048 + block, l.end());
    std::vector<float> ra(r.begin() + 2048 + block, r.end());
    auto lb = la;
    auto rb = ra;
    run(*a, la, ra);
    run(b, lb, rb);
    CHECK(la == lb);
    CHECK(ra == rb);
}

TEST_CASE("track filter: in a track's chain", "[fx][filter][engine]")
{
    auto engine = std::make_unique<Engine>(manual_config());
    engine->prepare(rate, block);
    engine->publish(0, pun::test::sampler_snapshot(pun::test::dc_sample(0.05f, 480000), 60,
                                                   pun::test::instant_envelope()));
    REQUIRE(engine->push_command(Command::make_note_on(60, 1.0f, 0, 0)));
    std::vector<float> l;
    std::vector<float> r;
    render(*engine, l, r);
    const float dry = l[block / 2];
    REQUIRE(dry > 0.0f);

    // A DC passes a low-pass and is removed by a high-pass.
    REQUIRE(engine->set_track_fx(0, 0, EffectType::filter));
    for (int b = 0; b < 40; ++b) {
        render(*engine, l, r);
    }
    CHECK(l[block / 2] == Catch::Approx(dry).epsilon(1e-3));
    REQUIRE(engine->set_track_fx_param(0, 0, F::mode, static_cast<float>(F::high_pass)));
    CHECK(engine->track_fx(0).slots[0].params.values[F::mode] == static_cast<float>(F::high_pass));
    for (int b = 0; b < 40; ++b) {
        render(*engine, l, r);
    }
    CHECK(std::fabs(l[block / 2]) < 1e-4f);
    // Mix 0.5: HP 12 dB's matched dry is an inverted all-pass, -1 at DC.
    // Half of it and nothing of the wet: -dry / 2. (Its magnitude is the
    // point: a DC is half as loud, like any signal the filter removes.)
    REQUIRE(engine->set_track_fx_mix(0, 0, 0.5f));
    for (int b = 0; b < 40; ++b) {
        render(*engine, l, r);
    }
    CHECK(std::fabs(l[block / 2]) == Catch::Approx(0.5f * dry).epsilon(1e-3));
    CHECK(l == r);
}

TEST_CASE("track filter: running in every slot doesn't allocate or lock on the audio thread",
          "[fx][filter][engine][realtime][rt-guard]")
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
                REQUIRE(engine.set_track_fx(t, s, EffectType::filter));
            }
        }
        std::vector<float> l;
        std::vector<float> r;
        for (int round = 0; round < 40; ++round) {
            for (std::size_t t = 0; t < engine.track_count(); ++t) {
                const auto k = static_cast<std::size_t>(round * 5 + static_cast<int>(t) * 3);
                (void)engine.set_track_fx_param(t, k % 4, F::mode, static_cast<float>(k % 4));
                (void)engine.set_track_fx_param(t, (k + 1) % 4, F::cutoff, 20.0f + static_cast<float>(k % 40) * 500.0f);
                (void)engine.set_track_fx_param(t, (k + 2) % 4, F::reso, static_cast<float>(k % 5) * 0.25f);
                (void)engine.set_track_fx_param(t, (k + 3) % 4, F::slope, static_cast<float>(k % 2));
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
