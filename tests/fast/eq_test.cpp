// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// EQ (issue #227, ADR 0250): a channel-strip TRACK FX of TPT state-variable
// filters: a 24 dB / octave low cut, a low shelf, a mid bell and a high
// shelf. The measured response of each band against the analytic curve (the
// RBJ cookbook's biquads, the Butterworth high-pass) and the static
// response function, neutral bit for bit, click-free sweeps, jumps and
// modulation, the tail, and the audio thread.

#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/effect.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/fx_chain.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <memory>
#include <random>
#include <string>
#include <vector>

using pun::engine::Command;
using pun::engine::EffectParams;
using pun::engine::EffectType;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::EqEffect;
using pun::engine::Event;

namespace {

using Q = EqEffect;

constexpr double rate = 48000.0;
constexpr std::uint32_t block = 128;
constexpr double pi = 3.14159265358979323846;

EffectParams defaults()
{
    return pun::engine::default_effect_params(EffectType::eq);
}

std::unique_ptr<Q> prepared(const EffectParams& p, double sample_rate = rate)
{
    auto e = std::make_unique<Q>();
    e->prepare(sample_rate, block);
    e->set_params(p);
    return e;
}

// Runs `l` / `r` through `e` in blocks, in place.
void run(Q& e, std::vector<float>& l, std::vector<float>& r)
{
    for (std::size_t at = 0; at < l.size(); at += block) {
        const auto n = static_cast<std::uint32_t>(std::min<std::size_t>(block, l.size() - at));
        e.process(l.data() + at, r.data() + at, n);
    }
}

// The impulse response, `frames` long (left; the right gets the same).
std::vector<float> impulse_response(Q& e, std::size_t frames)
{
    std::vector<float> l(frames, 0.0f);
    std::vector<float> r(frames, 0.0f);
    l[0] = 1.0f;
    r[0] = 1.0f;
    run(e, l, r);
    REQUIRE(l == r);
    return l;
}

// The response at `hz` of an impulse response (its DFT there), in dB.
double measured_db(const std::vector<float>& ir, double hz, double sample_rate = rate)
{
    const double w = 2.0 * pi * hz / sample_rate;
    const std::complex<double> turn{std::cos(w), -std::sin(w)};
    std::complex<double> z{1.0, 0.0};
    std::complex<double> sum{0.0, 0.0};
    for (std::size_t i = 0; i < ir.size(); ++i) {
        sum += static_cast<double>(ir[i]) * z;
        z *= turn;
        if ((i & 1023) == 1023) {
            z /= std::abs(z); // keep the rotation on the unit circle
        }
    }
    return 20.0 * std::log10(std::abs(sum));
}

// The analytic curves: the RBJ cookbook's biquads (bilinear, prewarped at
// f0) and the 4-pole Butterworth high-pass, magnitude in dB at `hz`.
struct Biquad {
    double b0, b1, b2, a0, a1, a2;
};

double biquad_db(const Biquad& q, double hz, double sample_rate = rate)
{
    const double w = 2.0 * pi * hz / sample_rate;
    const std::complex<double> z1 = std::polar(1.0, -w);
    const std::complex<double> z2 = z1 * z1;
    const std::complex<double> h = (q.b0 + q.b1 * z1 + q.b2 * z2) / (q.a0 + q.a1 * z1 + q.a2 * z2);
    return 20.0 * std::log10(std::abs(h));
}

Biquad rbj_low_shelf(double f0, double db, double sample_rate = rate)
{
    const double a = std::pow(10.0, db / 40.0);
    const double w0 = 2.0 * pi * f0 / sample_rate;
    const double c = std::cos(w0);
    const double alpha = std::sin(w0) / (2.0 * (1.0 / std::sqrt(2.0)));
    const double sa = 2.0 * std::sqrt(a) * alpha;
    return {a * ((a + 1) - (a - 1) * c + sa), 2 * a * ((a - 1) - (a + 1) * c), a * ((a + 1) - (a - 1) * c - sa),
            (a + 1) + (a - 1) * c + sa,       -2 * ((a - 1) + (a + 1) * c),    (a + 1) + (a - 1) * c - sa};
}

Biquad rbj_high_shelf(double f0, double db, double sample_rate = rate)
{
    const double a = std::pow(10.0, db / 40.0);
    const double w0 = 2.0 * pi * f0 / sample_rate;
    const double c = std::cos(w0);
    const double alpha = std::sin(w0) / (2.0 * (1.0 / std::sqrt(2.0)));
    const double sa = 2.0 * std::sqrt(a) * alpha;
    return {a * ((a + 1) + (a - 1) * c + sa), -2 * a * ((a - 1) + (a + 1) * c), a * ((a + 1) + (a - 1) * c - sa),
            (a + 1) - (a - 1) * c + sa,       2 * ((a - 1) - (a + 1) * c),      (a + 1) - (a - 1) * c - sa};
}

Biquad rbj_peak(double f0, double db, double q, double sample_rate = rate)
{
    const double a = std::pow(10.0, db / 40.0);
    const double w0 = 2.0 * pi * f0 / sample_rate;
    const double c = std::cos(w0);
    const double alpha = std::sin(w0) / (2.0 * q);
    return {1 + alpha * a, -2 * c, 1 - alpha * a, 1 + alpha / a, -2 * c, 1 - alpha / a};
}

double butterworth_hp4_db(double fc, double hz, double sample_rate = rate)
{
    const double w = std::tan(pi * hz / sample_rate) / std::tan(pi * fc / sample_rate);
    const double w8 = std::pow(w, 8.0);
    return 10.0 * std::log10(w8 / (1.0 + w8));
}

// 41 frequencies, 20 Hz to 20 kHz, log.
std::vector<double> sweep_points()
{
    std::vector<double> f;
    for (int i = 0; i <= 40; ++i) {
        f.push_back(20.0 * std::pow(1000.0, i / 40.0));
    }
    return f;
}

std::vector<float> sine(double hz, float amp, std::size_t frames)
{
    std::vector<float> s(frames);
    for (std::size_t i = 0; i < frames; ++i) {
        s[i] = amp * static_cast<float>(std::sin(2.0 * pi * hz * static_cast<double>(i) / rate));
    }
    return s;
}

std::vector<float> noise(std::size_t frames, std::uint32_t seed, float amp = 0.5f)
{
    std::mt19937 rng(seed);
    std::uniform_real_distribution<float> u(-amp, amp);
    std::vector<float> s(frames);
    for (float& v : s) {
        v = u(rng);
    }
    return s;
}

// A click is a kink: a step in the third difference far above what a sine
// at `hz` of the signal's peak level has, (2 sin(pi hz / rate))^3 x peak.
// The coefficients move linearly within each 16-frame chunk, so a move
// bends the output's envelope at the chunk edges; those bends are allowed
// up to 1/1000 of the peak (60 dB down; a step of that size would show).
struct Kinks {
    double third = 0.0; // the largest third difference
    double own = 0.0;   // a sine's at the window's peak level
    double peak = 0.0;

    [[nodiscard]] double limit(double factor) const { return factor * own + 1e-3 * peak; }
};

Kinks kinks(const std::vector<float>& s, std::size_t from, std::size_t to, double hz)
{
    Kinks k;
    for (std::size_t i = from; i < to; ++i) {
        const double d3 = static_cast<double>(s[i]) - 3.0 * s[i - 1] + 3.0 * s[i - 2] - s[i - 3];
        k.third = std::max(k.third, std::fabs(d3));
        k.peak = std::max(k.peak, std::fabs(static_cast<double>(s[i])));
    }
    k.own = k.peak * std::pow(2.0 * std::sin(pi * hz / rate), 3.0);
    return k;
}

EngineConfig manual_config()
{
    EngineConfig config = pun::test::manual_pitch_cache({}, 12);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    return config;
}

std::unique_ptr<Engine> dc_engine(float value)
{
    auto engine = std::make_unique<Engine>(manual_config());
    engine->set_master_limit_on(false); // bit-exact MAIN: no limiter delay (issue #51)
    engine->prepare(rate, block);
    engine->publish(0, pun::test::sampler_snapshot(pun::test::dc_sample(value, 480000), 60,
                                                   pun::test::instant_envelope()));
    REQUIRE(engine->push_command(Command::make_note_on(60, 1.0f, 0, 0)));
    return engine;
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

TEST_CASE("eq: type, defaults, ranges and modulation specs", "[fx][eq]")
{
    CHECK(pun::engine::valid_effect_type(EffectType::eq));
    CHECK(static_cast<int>(EffectType::eq) == 10);
    CHECK(std::string(pun::engine::effect_type_name(EffectType::eq)) == "EQ");
    auto made = pun::engine::make_effect(EffectType::eq);
    REQUIRE(made != nullptr);
    CHECK(dynamic_cast<Q*>(made.get()) != nullptr);

    const auto p = defaults().values;
    CHECK(p[Q::low_cut] == 20.0f);
    CHECK_FALSE(Q::cut_on(p[Q::low_cut]));
    CHECK(Q::cut_on(20.5f));
    CHECK(p[Q::low_gain] == 0.0f);
    CHECK(p[Q::low_freq] == 100.0f);
    CHECK(p[Q::mid_gain] == 0.0f);
    CHECK(p[Q::mid_freq] == 1000.0f);
    CHECK(p[Q::mid_q] == 0.7f);
    CHECK(p[Q::high_gain] == 0.0f);
    CHECK(p[Q::high_freq] == 8000.0f);

    // All 8 are modulatable: frequencies and Q log, gains linear (ADR 0250).
    struct Spec {
        std::size_t index;
        float min;
        float max;
        pun::engine::ModCurve curve;
    };
    using pun::engine::ModCurve;
    const Spec specs[] = {
        {Q::low_cut, 20.0f, 1000.0f, ModCurve::log},    {Q::low_gain, -18.0f, 18.0f, ModCurve::linear},
        {Q::low_freq, 30.0f, 500.0f, ModCurve::log},    {Q::mid_gain, -18.0f, 18.0f, ModCurve::linear},
        {Q::mid_freq, 100.0f, 10000.0f, ModCurve::log}, {Q::mid_q, 0.3f, 10.0f, ModCurve::log},
        {Q::high_gain, -18.0f, 18.0f, ModCurve::linear}, {Q::high_freq, 1000.0f, 18000.0f, ModCurve::log},
    };
    for (const Spec& s : specs) {
        CAPTURE(s.index);
        const auto* spec = pun::engine::effect_mod_spec(EffectType::eq, s.index);
        REQUIRE(spec != nullptr);
        CHECK(spec->min == s.min);
        CHECK(spec->max == s.max);
        CHECK(spec->curve == s.curve);
    }
    CHECK(pun::engine::effect_mod_spec(EffectType::eq, pun::engine::effect_param_count) == nullptr);

    // At the defaults the curve is flat at 0 dB, whatever the Mix.
    for (const double f : sweep_points()) {
        CHECK(Q::response_db(defaults(), f, rate) == 0.0);
        CHECK(Q::response_db(defaults(), f, rate, 0.3f) == 0.0);
    }
}

TEST_CASE("eq: at the defaults the sound passes bit for bit, and again once a band is back at 0 dB", "[fx][eq]")
{
    const auto in = noise(48000, 7);
    auto e = prepared(defaults());
    auto l = in;
    auto r = in;
    std::reverse(r.begin(), r.end());
    const auto r_in = r;
    run(*e, l, r);
    CHECK(l == in);
    CHECK(r == r_in);
    CHECK(e->idle());
    CHECK(e->tail_frames() == 0);
    for (int b = 0; b < Q::band_count; ++b) {
        CHECK_FALSE(e->band_running(b));
    }

    // The frequencies and Q alone change nothing: a band at 0 dB is not run.
    EffectParams p = defaults();
    p.values[Q::low_freq] = 300.0f;
    p.values[Q::mid_freq] = 3000.0f;
    p.values[Q::mid_q] = 8.0f;
    p.values[Q::high_freq] = 2000.0f;
    e->set_params(p);
    l = in;
    r = r_in;
    run(*e, l, r);
    CHECK(l == in);
    CHECK(r == r_in);

    // Every band on, then back to the defaults: once glided there, bit-exact again.
    EffectParams on = p;
    on.values[Q::low_cut] = 200.0f;
    on.values[Q::low_gain] = 6.0f;
    on.values[Q::mid_gain] = -9.0f;
    on.values[Q::high_gain] = 12.0f;
    e->set_params(on);
    l = in;
    r = r_in;
    run(*e, l, r);
    CHECK(l != in);
    for (int b = 0; b < Q::band_count; ++b) {
        CHECK(e->band_running(b));
    }
    CHECK(e->tail_frames() > 0);
    e->set_params(defaults());
    l = in;
    r = r_in;
    run(*e, l, r); // a second: the glide has settled
    for (int b = 0; b < Q::band_count; ++b) {
        CHECK_FALSE(e->band_running(b));
    }
    CHECK(e->idle());
    CHECK(e->tail_frames() == 0);
    l = in;
    r = r_in;
    run(*e, l, r);
    CHECK(l == in);
    CHECK(r == r_in);
}

TEST_CASE("eq: each band's measured response is the analytic curve and the response function's", "[fx][eq]")
{
    struct Case {
        const char* name;
        std::size_t gain_index;
        std::size_t freq_index;
        float freq;
        float db;
        float q;
    };
    const Case cases[] = {
        {"low shelf +12 dB at 100 Hz", Q::low_gain, Q::low_freq, 100.0f, 12.0f, 0.7f},
        {"low shelf -9 dB at 300 Hz", Q::low_gain, Q::low_freq, 300.0f, -9.0f, 0.7f},
        {"low shelf +18 dB at 30 Hz", Q::low_gain, Q::low_freq, 30.0f, 18.0f, 0.7f},
        {"low shelf -18 dB at 500 Hz", Q::low_gain, Q::low_freq, 500.0f, -18.0f, 0.7f},
        {"bell +18 dB at 1 kHz, Q 0.7", Q::mid_gain, Q::mid_freq, 1000.0f, 18.0f, 0.7f},
        {"bell -12 dB at 200 Hz, Q 4", Q::mid_gain, Q::mid_freq, 200.0f, -12.0f, 4.0f},
        {"bell +6 dB at 8 kHz, Q 10", Q::mid_gain, Q::mid_freq, 8000.0f, 6.0f, 10.0f},
        {"bell +18 dB at 300 Hz, Q 10", Q::mid_gain, Q::mid_freq, 300.0f, 18.0f, 10.0f},
        {"bell -18 dB at 10 kHz, Q 0.3", Q::mid_gain, Q::mid_freq, 10000.0f, -18.0f, 0.3f},
        {"high shelf +9 dB at 8 kHz", Q::high_gain, Q::high_freq, 8000.0f, 9.0f, 0.7f},
        {"high shelf -18 dB at 1 kHz", Q::high_gain, Q::high_freq, 1000.0f, -18.0f, 0.7f},
        {"high shelf +18 dB at 18 kHz", Q::high_gain, Q::high_freq, 18000.0f, 18.0f, 0.7f},
    };
    for (const Case& c : cases) {
        CAPTURE(c.name);
        EffectParams p = defaults();
        p.values[c.gain_index] = c.db;
        p.values[c.freq_index] = c.freq;
        p.values[Q::mid_q] = c.q;
        auto e = prepared(p);
        const auto ir = impulse_response(*e, 65536);
        const Biquad ref = c.gain_index == Q::low_gain ? rbj_low_shelf(c.freq, c.db)
                           : c.gain_index == Q::mid_gain ? rbj_peak(c.freq, c.db, c.q)
                                                         : rbj_high_shelf(c.freq, c.db);
        double worst_measured = 0.0;
        double worst_function = 0.0;
        auto points = sweep_points();
        points.push_back(c.freq);
        for (const double f : points) {
            const double want = biquad_db(ref, f);
            worst_measured = std::max(worst_measured, std::fabs(measured_db(ir, f) - want));
            worst_function = std::max(worst_function, std::fabs(Q::response_db(p, f, rate) - want));
        }
        // At the band's frequency: the gain (bell), half of it (shelves).
        const double at = Q::response_db(p, c.freq, rate);
        CHECK(at == Catch::Approx(c.gain_index == Q::mid_gain ? c.db : 0.5 * c.db).margin(1e-6));
        std::printf("eq %s: measured within %.6f dB of the analytic curve, the response function within %.2e dB\n",
                    c.name, worst_measured, worst_function);
        CHECK(worst_measured < 0.005);
        CHECK(worst_function < 1e-9);
    }
}

TEST_CASE("eq: the low cut is a 24 dB / octave Butterworth high-pass", "[fx][eq]")
{
    for (const float fc : {30.0f, 120.0f, 400.0f, 1000.0f}) {
        CAPTURE(fc);
        EffectParams p = defaults();
        p.values[Q::low_cut] = fc;
        auto e = prepared(p);
        const auto ir = impulse_response(*e, 65536);
        double worst = 0.0;
        for (const double f : sweep_points()) {
            const double want = butterworth_hp4_db(fc, f);
            CHECK(Q::response_db(p, f, rate) == Catch::Approx(want).margin(1e-9));
            if (want > -60.0) { // above the float output's noise floor
                worst = std::max(worst, std::fabs(measured_db(ir, f) - want));
            }
        }
        CHECK(worst < 0.005);
        // -3 dB at the frequency; 24 dB per octave below it.
        CHECK(measured_db(ir, fc) == Catch::Approx(-3.0103).margin(0.005));
        const double slope = measured_db(ir, fc / 4.0) - measured_db(ir, fc / 8.0);
        std::printf("eq low cut at %.0f Hz: %.2f dB per octave (two octaves below), -3 dB point %.4f dB\n",
                    static_cast<double>(fc), slope, measured_db(ir, fc));
        CHECK(slope == Catch::Approx(24.0).margin(0.2));
        CHECK(e->band_running(Q::cut_band));
    }
    // OFF at 20 Hz (and below): not run; anything above runs.
    EffectParams p = defaults();
    p.values[Q::low_cut] = 5.0f; // clamped to 20: OFF
    auto off = prepared(p);
    auto l = noise(4800, 3);
    auto r = l;
    const auto in = l;
    run(*off, l, r);
    CHECK(l == in);
    CHECK_FALSE(off->band_running(Q::cut_band));
    p.values[Q::low_cut] = 20.5f;
    CHECK(Q::response_db(p, 20.5, rate) == Catch::Approx(-3.0103).margin(1e-3));
    auto on = prepared(p);
    run(*on, l, r);
    CHECK(on->band_running(Q::cut_band));
}

TEST_CASE("eq: the bands in series are the product of their curves, and the Mix blends the input", "[fx][eq]")
{
    EffectParams p = defaults();
    p.values[Q::low_cut] = 60.0f;
    p.values[Q::low_gain] = 5.0f;
    p.values[Q::low_freq] = 150.0f;
    p.values[Q::mid_gain] = -7.0f;
    p.values[Q::mid_freq] = 1200.0f;
    p.values[Q::mid_q] = 2.0f;
    p.values[Q::high_gain] = 4.0f;
    p.values[Q::high_freq] = 6000.0f;
    auto e = prepared(p);
    const auto ir = impulse_response(*e, 65536);
    double worst = 0.0;
    for (const double f : sweep_points()) {
        const double want = butterworth_hp4_db(60.0, f) + biquad_db(rbj_low_shelf(150.0, 5.0), f) +
                            biquad_db(rbj_peak(1200.0, -7.0, 2.0), f) + biquad_db(rbj_high_shelf(6000.0, 4.0), f);
        CHECK(Q::response_db(p, f, rate) == Catch::Approx(want).margin(1e-9));
        if (want > -60.0) {
            worst = std::max(worst, std::fabs(measured_db(ir, f) - want));
        }
    }
    CHECK(worst < 0.005);

    // The Mix as the chain blends it: a sine through a chain at Mix 0.5.
    EffectParams bell = defaults();
    bell.values[Q::mid_gain] = 12.0f;
    bell.values[Q::mid_freq] = 1000.0f;
    bell.values[Q::mid_q] = 1.0f;
    CHECK(Q::response_db(bell, 1000.0, rate, 0.0f) == Catch::Approx(0.0).margin(1e-12));
    const double wet = std::pow(10.0, 12.0 / 20.0);
    CHECK(Q::response_db(bell, 1000.0, rate, 0.5f) == Catch::Approx(20.0 * std::log10(0.5 + 0.5 * wet)).margin(1e-9));
    for (const double hz : {300.0, 1000.0, 2500.0}) {
        CAPTURE(hz);
        pun::engine::FxChain chain(16, 0);
        pun::engine::FxScratch scratch;
        scratch.prepare(block);
        chain.prepare(rate, block, 960);
        REQUIRE(chain.set(0, EffectType::eq));
        for (std::size_t i = 0; i < pun::engine::effect_param_count; ++i) {
            REQUIRE(chain.set_param(0, i, bell.values[i]));
        }
        REQUIRE(chain.set_mix(0, 0.5f));
        const auto in = sine(hz, 0.25f, 48000);
        auto l = in;
        auto r = in;
        for (std::size_t at = 0; at < l.size(); at += block) {
            (void)chain.process(l.data() + at, r.data() + at, block, true, scratch);
        }
        double out = 0.0;
        double ref = 0.0;
        for (std::size_t i = 24000; i < 48000; ++i) {
            out += static_cast<double>(l[i]) * l[i];
            ref += static_cast<double>(in[i]) * in[i];
        }
        CHECK(10.0 * std::log10(out / ref) == Catch::Approx(Q::response_db(bell, hz, rate, 0.5f)).margin(0.01));
    }
}

TEST_CASE("eq: the response at other sample rates, frequencies held below Nyquist", "[fx][eq]")
{
    for (const double sr : {44100.0, 96000.0}) {
        CAPTURE(sr);
        EffectParams p = defaults();
        p.values[Q::high_gain] = 18.0f;
        p.values[Q::high_freq] = 18000.0f;
        p.values[Q::mid_gain] = 10.0f;
        p.values[Q::mid_freq] = 10000.0f;
        p.values[Q::mid_q] = 3.0f;
        auto e = prepared(p, sr);
        const auto ir = impulse_response(*e, 65536);
        for (const double f : {1000.0, 5000.0, 10000.0, 15000.0, 20000.0}) {
            const double want = biquad_db(rbj_peak(10000.0, 10.0, 3.0, sr), f, sr) +
                                biquad_db(rbj_high_shelf(18000.0, 18.0, sr), f, sr);
            CHECK(Q::response_db(p, f, sr) == Catch::Approx(want).margin(1e-9));
            CHECK(measured_db(ir, f, sr) == Catch::Approx(want).margin(0.005));
        }
    }
}

TEST_CASE("eq: frequency and Q sweeps don't click", "[fx][eq]")
{
    // Each frequency swept over its range and back in 1 s each way, a block
    // at a time (as a knob does), with every band at +-18 dB and the bell
    // at Q 10, on a sine at -12 dBFS. A click is a third difference well
    // above the sine's own at the output's peak level.
    struct Sweep {
        std::size_t index;
        float from;
        float to;
        double hz; // the test sine
    };
    const Sweep sweeps[] = {
        {Q::low_cut, 20.0f, 1000.0f, 1500.0},  {Q::low_freq, 30.0f, 500.0f, 200.0},
        {Q::mid_freq, 100.0f, 10000.0f, 1000.0}, {Q::mid_q, 0.3f, 10.0f, 1000.0},
        {Q::high_freq, 1000.0f, 18000.0f, 3000.0},
    };
    for (const float sign : {1.0f, -1.0f}) {
        for (const Sweep& s : sweeps) {
            CAPTURE(s.index, sign);
            EffectParams p = defaults();
            p.values[Q::low_gain] = 18.0f * sign;
            p.values[Q::mid_gain] = 18.0f * sign;
            p.values[Q::mid_q] = 10.0f;
            p.values[Q::high_gain] = 18.0f * sign;
            auto e = prepared(p);
            const auto in = sine(s.hz, 0.25f, 3 * 48000 + 9600);
            auto l = in;
            auto r = in;
            const std::size_t sweep = 48000;
            const std::size_t from = 9600;
            const float lo = std::log2(s.from);
            const float hi = std::log2(s.to);
            for (std::size_t at = 0; at < l.size(); at += block) {
                float u = 0.0f;
                if (at >= from && at < from + 2 * sweep) {
                    const float t = static_cast<float>(at - from) / static_cast<float>(sweep);
                    u = t <= 1.0f ? t : 2.0f - t;
                }
                p.values[s.index] = std::exp2(lo + (hi - lo) * u);
                e->set_params(p);
                const auto n = static_cast<std::uint32_t>(std::min<std::size_t>(block, l.size() - at));
                e->process(l.data() + at, r.data() + at, n);
            }
            const Kinks k = kinks(l, from - 2400, from + 2 * sweep + 9600, s.hz);
            std::printf("eq sweep of parameter %zu (%+.0f dB): largest third difference %.5f, the sine's %.5f\n",
                        s.index, 18.0 * static_cast<double>(sign), k.third, k.own);
            CHECK(k.third < k.limit(2.0));
        }
    }
}

TEST_CASE("eq: gain jumps, the low cut switched on and off, and Q jumps don't click", "[fx][eq]")
{
    struct Jump {
        std::size_t index;
        float to;
        double hz;
    };
    const Jump jumps[] = {
        {Q::low_gain, 18.0f, 150.0},   {Q::low_gain, -18.0f, 150.0}, {Q::mid_gain, 18.0f, 1000.0},
        {Q::mid_gain, -18.0f, 1000.0}, {Q::high_gain, 18.0f, 6000.0}, {Q::high_gain, -18.0f, 6000.0},
        {Q::low_cut, 1000.0f, 800.0},  {Q::low_cut, 300.0f, 400.0},   {Q::mid_q, 0.3f, 1100.0},
    };
    for (const Jump& j : jumps) {
        CAPTURE(j.index, j.to);
        EffectParams base = defaults();
        base.values[Q::mid_q] = 10.0f;
        if (j.index == Q::mid_q) {
            base.values[Q::mid_gain] = 18.0f; // a bell on, its Q jumps
        }
        EffectParams moved = base;
        moved.values[j.index] = j.to;
        auto e = prepared(base);
        const auto in = sine(j.hz, 0.25f, 4 * 9600);
        auto l = in;
        auto r = in;
        // On at 9600, off (back) at 19200, on again at 28800: instant moves.
        for (std::size_t at = 0; at < l.size(); at += block) {
            const std::size_t phase = at / 9600;
            e->set_params(phase % 2 == 1 || phase == 3 ? moved : base);
            e->process(l.data() + at, r.data() + at, block);
        }
        const Kinks k = kinks(l, 4800, l.size(), j.hz);
        // The same moves without the glide: the steady outputs spliced (each
        // effect settled on its own), which steps at every switch.
        auto a = prepared(base);
        auto b = prepared(moved);
        auto la = in;
        auto ra = in;
        auto lb = in;
        auto rb = in;
        run(*a, la, ra);
        run(*b, lb, rb);
        std::vector<float> spliced(l.size());
        for (std::size_t i = 0; i < l.size(); ++i) {
            const std::size_t phase = i / 9600;
            spliced[i] = phase % 2 == 1 || phase == 3 ? lb[i] : la[i];
        }
        const Kinks hard = kinks(spliced, 4800, l.size(), j.hz);
        std::printf("eq jump of parameter %zu to %.1f: largest third difference %.5f, the sine's %.5f "
                    "(spliced without the glide: %.5f)\n",
                    j.index, static_cast<double>(j.to), k.third, k.own, hard.third);
        CHECK(k.third < k.limit(1.5));
        // Above the sine's own: far below the steps of the move without the glide.
        CHECK(std::max(0.0, k.third - k.own) < 0.05 * (hard.third - hard.own));
    }
}

TEST_CASE("eq: random moves every 32 frames, NaN among them, stay stable", "[fx][eq]")
{
    std::mt19937 rng(11);
    std::uniform_real_distribution<float> u(0.0f, 1.0f);
    const auto in = noise(5 * 48000, 5, 0.25f);
    auto e = prepared(defaults());
    auto l = in;
    auto r = in;
    const auto spec = [](std::size_t i, float t) {
        const auto* s = pun::engine::effect_mod_spec(EffectType::eq, i);
        return s->curve == pun::engine::ModCurve::log ? s->min * std::pow(s->max / s->min, t)
                                                      : s->min + (s->max - s->min) * t;
    };
    EffectParams p = defaults();
    for (std::size_t at = 0; at < l.size(); at += 32) {
        for (std::size_t i = 0; i < pun::engine::effect_param_count; ++i) {
            const float t = u(rng);
            p.values[i] = t < 0.02f ? std::numeric_limits<float>::quiet_NaN() : spec(i, std::min(1.0f, t * 1.1f));
        }
        e->set_params(p);
        e->process(l.data() + at, r.data() + at, 32);
    }
    float peak = 0.0f;
    for (std::size_t i = 0; i < l.size(); ++i) {
        REQUIRE(std::isfinite(l[i]));
        REQUIRE(std::isfinite(r[i]));
        peak = std::max({peak, std::fabs(l[i]), std::fabs(r[i])});
    }
    std::printf("eq random moves: peak %.3f on a noise of peak 0.25\n", static_cast<double>(peak));
    CHECK(peak < 0.25f * 100.0f); // +40 dB at most (three bands of +18 dB can stack)
}

TEST_CASE("eq: every parameter is modulatable in a chain, and a swept bell doesn't click", "[fx][eq][modulation]")
{
    EffectParams base = defaults();
    base.values[Q::low_cut] = 40.0f;
    base.values[Q::low_gain] = 6.0f;
    base.values[Q::mid_gain] = 9.0f;
    base.values[Q::mid_q] = 2.0f;
    base.values[Q::high_gain] = -6.0f;
    const auto in = noise(24000, 9, 0.25f);
    const auto render_chain = [&](std::size_t index, float sum) {
        pun::engine::FxChain chain(16, 0);
        pun::engine::FxScratch scratch;
        scratch.prepare(block);
        chain.prepare(rate, block, 960);
        REQUIRE(chain.set(0, EffectType::eq));
        for (std::size_t i = 0; i < pun::engine::effect_param_count; ++i) {
            REQUIRE(chain.set_param(0, i, base.values[i]));
        }
        std::vector<float> mod(pun::engine::fx_mod_size, 0.0f);
        mod[index] = sum;
        auto l = in;
        auto r = in;
        for (std::size_t at = 0; at < l.size(); at += 32) {
            (void)chain.process(l.data() + at, r.data() + at, 32, true, scratch, {}, mod.data());
        }
        return l;
    };
    const auto plain = render_chain(0, 0.0f);
    for (std::size_t i = 0; i < pun::engine::effect_param_count; ++i) {
        CAPTURE(i);
        const auto moved = render_chain(i, 0.3f);
        double diff = 0.0;
        for (std::size_t f = 12000; f < moved.size(); ++f) {
            diff = std::max(diff, std::fabs(static_cast<double>(moved[f]) - plain[f]));
        }
        CHECK(diff > 1e-3);
    }

    // A wah: an LFO (2 Hz, full range) on the bell's frequency, per 32-frame
    // sub-block, on a 700 Hz sine.
    pun::engine::FxChain chain(16, 0);
    pun::engine::FxScratch scratch;
    scratch.prepare(block);
    chain.prepare(rate, block, 960);
    REQUIRE(chain.set(0, EffectType::eq));
    REQUIRE(chain.set_param(0, Q::mid_gain, 18.0f));
    REQUIRE(chain.set_param(0, Q::mid_q, 6.0f));
    REQUIRE(chain.set_param(0, Q::mid_freq, 700.0f));
    std::vector<float> mod(pun::engine::fx_mod_size, 0.0f);
    const auto s = sine(700.0, 0.1f, 3 * 48000);
    auto l = s;
    auto r = s;
    for (std::size_t at = 0; at < l.size(); at += 32) {
        mod[Q::mid_freq] = 0.5f * static_cast<float>(std::sin(2.0 * pi * 2.0 * static_cast<double>(at) / rate));
        (void)chain.process(l.data() + at, r.data() + at, 32, true, scratch, {}, mod.data());
    }
    const Kinks k = kinks(l, 9600, l.size(), 700.0);
    std::printf("eq bell swept by an LFO: largest third difference %.5f, the sine's %.5f\n", k.third, k.own);
    CHECK(k.third < k.limit(2.0));
}

TEST_CASE("eq: the tail covers the filters' ring, and there is no latency", "[fx][eq]")
{
    EffectParams p = defaults();
    p.values[Q::mid_gain] = 18.0f;
    p.values[Q::mid_freq] = 100.0f;
    p.values[Q::mid_q] = 10.0f;
    p.values[Q::low_cut] = 20.5f;
    p.values[Q::low_gain] = 18.0f;
    p.values[Q::low_freq] = 30.0f;
    auto e = prepared(p);
    const auto ir = impulse_response(*e, 4 * 48000);
    float peak = 0.0f;
    std::size_t peak_at = 0;
    std::size_t last = 0;
    for (std::size_t i = 0; i < ir.size(); ++i) {
        if (std::fabs(ir[i]) > peak) {
            peak = std::fabs(ir[i]);
            peak_at = i;
        }
    }
    for (std::size_t i = 0; i < ir.size(); ++i) {
        if (std::fabs(ir[i]) > 1e-6f * peak) {
            last = i;
        }
    }
    std::printf("eq ring: below -120 dB after %zu frames, tail_frames %u\n", last,
                static_cast<unsigned>(e->tail_frames()));
    CHECK(peak_at == 0); // no latency: the impulse comes out at once
    CHECK(last < e->tail_frames());
    CHECK(e->tail_frames() < 10 * 48000 + Q::chunk);

    // A cut-only EQ: a short tail. Neutral: none.
    EffectParams cut = defaults();
    cut.values[Q::mid_gain] = -6.0f;
    cut.values[Q::mid_freq] = 2000.0f;
    auto c = prepared(cut);
    (void)impulse_response(*c, 1024);
    CHECK(c->tail_frames() > 0);
    CHECK(c->tail_frames() < 4800);
    CHECK(prepared(defaults())->tail_frames() == 0);
}

TEST_CASE("eq: copy_state_from continues identically", "[fx][eq]")
{
    EffectParams p = defaults();
    p.values[Q::low_cut] = 90.0f;
    p.values[Q::mid_gain] = 7.0f;
    p.values[Q::high_gain] = -5.0f;
    auto a = prepared(p);
    auto b = prepared(p);
    auto l = noise(4800 + 37, 2);
    auto r = noise(4800 + 37, 3);
    a->process(l.data(), r.data(), 37);
    p.values[Q::mid_freq] = 3000.0f; // gliding as the copy is taken
    a->set_params(p);
    b->set_params(p);
    a->process(l.data() + 37, r.data() + 37, 100);
    b->copy_state_from(*a);
    auto l2 = l;
    auto r2 = r;
    a->process(l.data() + 137, r.data() + 137, 4700);
    b->process(l2.data() + 137, r2.data() + 137, 4700);
    CHECK(l == l2);
    CHECK(r == r2);
}

TEST_CASE("eq: in a track's chain, the low cut takes out DC and the low shelf lifts it", "[fx][eq][engine]")
{
    auto engine = dc_engine(0.25f);
    std::vector<float> l;
    std::vector<float> r;
    render(*engine, l, r);
    const float dry = l[block / 2];
    REQUIRE(dry > 0.0f);

    REQUIRE(engine->set_track_fx(0, 3, EffectType::eq));
    REQUIRE(engine->set_track_fx_param(0, 3, Q::low_gain, 6.0f));
    const auto status = engine->track_fx(0);
    CHECK(status.slots[3].type == EffectType::eq);
    CHECK(status.slots[3].mix == 1.0f);
    CHECK(status.slots[3].params.values[Q::low_gain] == 6.0f);
    CHECK(status.slots[3].params.values[Q::high_freq] == 8000.0f);
    for (int b = 0; b < 200; ++b) {
        render(*engine, l, r);
    }
    CHECK(l[block / 2] / dry == Catch::Approx(std::pow(10.0, 6.0 / 20.0)).epsilon(1e-4)); // A^2 at DC

    REQUIRE(engine->set_track_fx_param(0, 3, Q::low_cut, 200.0f));
    for (int b = 0; b < 400; ++b) {
        render(*engine, l, r);
    }
    CHECK(std::fabs(l[block / 2]) < 1e-4f * dry);
}

TEST_CASE("eq: moving in every slot doesn't allocate or lock on the audio thread",
          "[fx][eq][engine][realtime][rt-guard]")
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
            for (std::size_t s = 0; s < pun::engine::fx_slot_count; ++s) {
                REQUIRE(engine.set_track_fx(t, s, EffectType::eq));
                REQUIRE(engine.set_track_fx_param(t, s, Q::mid_gain, static_cast<float>(s) * 2.0f - 7.0f));
            }
        }
        std::vector<float> l;
        std::vector<float> r;
        for (int round = 0; round < 40; ++round) {
            for (std::size_t t = 0; t < engine.track_count(); ++t) {
                const auto k = static_cast<std::size_t>(round * 5 + static_cast<int>(t) * 3);
                const std::size_t param = k % pun::engine::effect_param_count;
                const auto* spec = pun::engine::effect_mod_spec(EffectType::eq, param);
                const float v = spec->min + (spec->max - spec->min) * static_cast<float>(k % 7) / 6.0f;
                (void)engine.set_track_fx_param(t, k % pun::engine::fx_slot_count, param, v);
                (void)engine.set_track_fx_mix(t, (k + 1) % pun::engine::fx_slot_count,
                                              static_cast<float>(k % 3) * 0.5f);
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
