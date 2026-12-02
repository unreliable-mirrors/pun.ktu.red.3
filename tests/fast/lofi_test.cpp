// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// LO-FI (issue #192, ADR 0222): AGE, WOW, FLUTTER, DRIVE, HISS, CRACKLE,
// LOW-PASS and HIGH-PASS, and the slot's Mix. Neutral at the defaults (the
// delay's latency aside), the drifts' pitch within range, the drive
// level-matched, the noise at its level, the band's corners, AGE
// monotonic, and seeded.

#include "support/audio_buffer.hpp"
#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"
#include "support/wav_file.hpp"

#include <pun/engine/effect.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/fx_chain.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <initializer_list>
#include <limits>
#include <memory>
#include <string>
#include <utility>
#include <vector>

using pun::engine::Command;
using pun::engine::EffectParams;
using pun::engine::EffectType;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::Event;
using L = pun::engine::LofiEffect;

namespace {

constexpr double rate = 48000.0;
constexpr double pi = 3.14159265358979323846;
constexpr std::uint32_t block = 128;

EffectParams params(std::initializer_list<std::pair<std::size_t, float>> values)
{
    EffectParams p = pun::engine::default_effect_params(EffectType::lofi);
    for (const auto& [index, v] : values) {
        p.values[index] = v;
    }
    return p;
}

std::unique_ptr<L> lofi(const EffectParams& p, std::uint64_t seed = 1, double at_rate = rate)
{
    auto e = std::make_unique<L>();
    e->seed(seed);
    e->prepare(at_rate, block);
    e->set_params(p);
    return e;
}

void run(L& e, std::vector<float>& l, std::vector<float>& r)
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

std::vector<float> noise(std::size_t frames, std::uint32_t seed, float amplitude = 0.5f)
{
    std::vector<float> s(frames);
    std::uint32_t x = seed;
    for (auto& v : s) {
        x = x * 1664525u + 1013904223u;
        v = amplitude * (static_cast<float>(x >> 8) / 8388608.0f - 1.0f);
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

double db(double v)
{
    return 20.0 * std::log10(std::max(v, 1e-30));
}

// The pitch of each cycle (positive zero crossings, linearly placed), in
// cents against `hz`, from frame `from` on.
std::vector<double> cents_per_cycle(const std::vector<float>& s, double hz, std::size_t from)
{
    std::vector<double> crossings;
    for (std::size_t i = std::max<std::size_t>(from, 1); i < s.size(); ++i) {
        if (s[i - 1] < 0.0f && s[i] >= 0.0f) {
            const double a = s[i - 1];
            const double b = s[i];
            crossings.push_back(static_cast<double>(i - 1) + a / (a - b));
        }
    }
    std::vector<double> cents;
    for (std::size_t k = 1; k < crossings.size(); ++k) {
        const double f = rate / (crossings[k] - crossings[k - 1]);
        cents.push_back(1200.0 * std::log2(f / hz));
    }
    return cents;
}

double max_abs(const std::vector<double>& v)
{
    double m = 0.0;
    for (const double x : v) {
        m = std::max(m, std::fabs(x));
    }
    return m;
}

// Through LO-FI with `p`: the gain (dB) of a sine at `hz`, settled.
double sine_gain_db(const EffectParams& p, double hz)
{
    auto e = lofi(p);
    std::vector<float> l = sine(hz, 0.5f, 24000);
    std::vector<float> r = l;
    run(*e, l, r);
    return db(rms(l, 12000, 24000) / (0.5 / std::sqrt(2.0)));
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

TEST_CASE("lofi: parameters, names, registration and latency", "[fx][lofi]")
{
    CHECK(pun::engine::valid_effect_type(EffectType::lofi));
    CHECK(std::string(pun::engine::effect_type_name(EffectType::lofi)) == "LO-FI");
    auto made = pun::engine::make_effect(EffectType::lofi);
    REQUIRE(made != nullptr);
    CHECK(dynamic_cast<L*>(made.get()) != nullptr);
    CHECK(made->has_dry_path()); // the delay: the dry is delayed alike

    const auto p = pun::engine::default_effect_params(EffectType::lofi);
    for (const float v : p.values) {
        CHECK(v == 0.0f);
    }
    // All 8 modulatable, 0..1 (ADR 0143).
    for (std::size_t i = 0; i < pun::engine::effect_param_count; ++i) {
        const auto* spec = pun::engine::effect_mod_spec(EffectType::lofi, i);
        REQUIRE(spec != nullptr);
        CHECK(spec->min == 0.0f);
        CHECK(spec->max == 1.0f);
    }

    CHECK(L::latency_frames(48000.0) == 96u);
    CHECK(L::latency_frames(44100.0) == 89u);
    CHECK(L::latency_frames(96000.0) == 192u);
    auto e = lofi(p);
    CHECK(e->latency() == 96u);

    CHECK(L::low_pass_hz(0.0f) == Catch::Approx(20000.0f));
    CHECK(L::low_pass_hz(1.0f) == Catch::Approx(1000.0f));
    CHECK(L::high_pass_hz(0.0f) == Catch::Approx(20.0f));
    CHECK(L::high_pass_hz(1.0f) == Catch::Approx(1000.0f));
    CHECK(L::band_open(0.0f) == 1.0f);
    CHECK(L::band_open(L::band_open_until) == 0.0f);
    CHECK(L::band_open(std::numeric_limits<float>::quiet_NaN()) == 1.0f);

    // The tail: endless while hiss or crackle sounds.
    CHECK(e->tail_frames() != pun::engine::Effect::endless_tail);
    e->set_params(params({{L::hiss, 0.1f}}));
    CHECK(e->tail_frames() == pun::engine::Effect::endless_tail);
    e->set_params(params({{L::age, 0.5f}}));
    CHECK(e->tail_frames() == pun::engine::Effect::endless_tail);
    e->set_params(params({{L::wow, 1.0f}, {L::low_pass, 1.0f}}));
    CHECK(e->tail_frames() != pun::engine::Effect::endless_tail);
}

TEST_CASE("lofi: the defaults are the input delayed by the latency, bit-exact", "[fx][lofi]")
{
    constexpr std::size_t n = 24000;
    const std::vector<float> in_l = noise(n, 11);
    const std::vector<float> in_r = noise(n, 12);
    auto e = lofi(pun::engine::default_effect_params(EffectType::lofi));
    const std::uint32_t lat = e->latency();
    std::vector<float> l = in_l;
    std::vector<float> r = in_r;
    run(*e, l, r);
    bool exact = true;
    for (std::size_t i = 0; i < n; ++i) {
        const float want_l = i < lat ? 0.0f : in_l[i - lat];
        const float want_r = i < lat ? 0.0f : in_r[i - lat];
        exact = exact && l[i] == want_l && r[i] == want_r;
    }
    CHECK(exact);

    // Back to the defaults after every part was up: bit-exact again.
    e->set_params(params({{L::age, 1.0f}, {L::drive, 1.0f}, {L::low_pass, 1.0f}, {L::high_pass, 1.0f}}));
    std::vector<float> busy_l = noise(n, 13);
    std::vector<float> busy_r = busy_l;
    run(*e, busy_l, busy_r);
    e->set_params(pun::engine::default_effect_params(EffectType::lofi));
    std::vector<float> settle_l(2 * n, 0.0f);
    std::vector<float> settle_r(2 * n, 0.0f);
    run(*e, settle_l, settle_r); // the wow's slew takes 0.25 s; the crackle dies out
    l = in_l;
    r = in_r;
    run(*e, l, r);
    exact = true;
    for (std::size_t i = lat; i < n; ++i) {
        exact = exact && l[i] == in_l[i - lat] && r[i] == in_r[i - lat];
    }
    CHECK(exact);

    // In a chain at Mix 0.5: the matched dry is delayed alike, no comb.
    pun::engine::FxChain chain(16, 0);
    pun::engine::FxScratch scratch;
    scratch.prepare(block);
    chain.prepare(rate, block, 960);
    REQUIRE(chain.set(0, EffectType::lofi));
    REQUIRE(chain.set_mix(0, 0.5f));
    l = in_l;
    r = in_r;
    for (std::size_t at = 0; at < n; at += block) {
        const auto k = static_cast<std::uint32_t>(std::min<std::size_t>(block, n - at));
        (void)chain.process(l.data() + at, r.data() + at, k, true, scratch);
    }
    float worst = 0.0f;
    for (std::size_t i = 4800; i < n; ++i) {
        worst = std::max({worst, std::fabs(l[i] - in_l[i - lat]), std::fabs(r[i] - in_r[i - lat])});
    }
    CHECK(worst < 1e-6f);
}

TEST_CASE("lofi: wow and flutter bend the pitch within their range", "[fx][lofi]")
{
    constexpr double hz = 1000.0;
    constexpr std::size_t n = 48000 * 20;
    const auto measure = [&](const EffectParams& p, double& left_max, double& right_max, double& lr_diff) {
        auto e = lofi(p, 5);
        std::vector<float> l = sine(hz, 0.5f, n);
        std::vector<float> r = l;
        run(*e, l, r);
        const auto cl = cents_per_cycle(l, hz, 24000);
        const auto cr = cents_per_cycle(r, hz, 24000);
        left_max = max_abs(cl);
        right_max = max_abs(cr);
        lr_diff = 0.0;
        for (std::size_t k = 0; k < std::min(cl.size(), cr.size()); ++k) {
            lr_diff = std::max(lr_diff, std::fabs(cl[k] - cr[k]));
        }
    };
    double wl = 0.0;
    double wr = 0.0;
    double wd = 0.0;
    measure(params({{L::wow, 1.0f}}), wl, wr, wd);
    CAPTURE(wl, wr, wd);
    CHECK(wl <= 25.0 + 0.5);
    CHECK(wr <= 25.0 + 0.5);
    CHECK(wl > 12.0); // it does wander, widely
    CHECK(wd > 0.5);  // L and R slightly apart
    CHECK(wd < 0.5 * wl);

    double fl = 0.0;
    double fr = 0.0;
    double fd = 0.0;
    measure(params({{L::flutter, 1.0f}}), fl, fr, fd);
    CAPTURE(fl, fr, fd);
    CHECK(fl <= 8.0 + 0.5);
    CHECK(fr <= 8.0 + 0.5);
    CHECK(fl > 4.0);

    // Half the amount, about half the deviation (the same drift: same seed).
    double hl = 0.0;
    double hr = 0.0;
    double hd = 0.0;
    measure(params({{L::wow, 0.5f}}), hl, hr, hd);
    CAPTURE(hl);
    CHECK(hl == Catch::Approx(0.5 * wl).epsilon(0.1));
}

TEST_CASE("lofi: the wow's rate is slow and the flutter's fast", "[fx][lofi]")
{
    // The pitch's zero crossings per second: a glide per half cycle.
    constexpr double hz = 1000.0;
    constexpr std::size_t n = 48000 * 20;
    const auto turns = [&](const EffectParams& p) {
        auto e = lofi(p, 9);
        std::vector<float> l = sine(hz, 0.5f, n);
        std::vector<float> r = l;
        run(*e, l, r);
        auto c = cents_per_cycle(l, hz, 24000);
        // Smooth over 5 cycles, then count sign changes.
        int changes = 0;
        double prev = 0.0;
        for (std::size_t k = 5; k < c.size(); ++k) {
            double m = 0.0;
            for (std::size_t j = k - 5; j < k; ++j) {
                m += c[j];
            }
            if (m * prev < 0.0) {
                ++changes;
            }
            if (m != 0.0) {
                prev = m;
            }
        }
        return static_cast<double>(changes) / 2.0 / (static_cast<double>(n - 24000) / rate); // cycles per second
    };
    const double wow_hz = turns(params({{L::wow, 1.0f}}));
    const double flutter_hz = turns(params({{L::flutter, 1.0f}}));
    CAPTURE(wow_hz, flutter_hz);
    // Glides now and then stay on one side, so a little below the range.
    CHECK(wow_hz > 0.3);
    CHECK(wow_hz < 1.6);
    CHECK(flutter_hz > 4.0);
    CHECK(flutter_hz < 12.5);
}

TEST_CASE("lofi: drive saturates and keeps the level within 1 dB", "[fx][lofi]")
{
    for (const float amplitude : {0.05f, 0.25f, 0.7f}) {
        for (const float drive : {0.3f, 1.0f}) {
            auto e = lofi(params({{L::drive, drive}}));
            constexpr std::size_t n = 96000;
            std::vector<float> in = sine(200.0, amplitude, n);
            std::vector<float> l = in;
            std::vector<float> r = in;
            run(*e, l, r);
            const double in_rms = rms(in, n / 2, n);
            const double out_rms = rms(l, n / 2, n);
            const double change = db(out_rms / in_rms);
            // Saturated: the residual against the delayed input.
            std::vector<float> residual(n);
            for (std::size_t i = 96; i < n; ++i) {
                residual[i] = l[i] - in[i - 96];
            }
            const double distortion = db(rms(residual, n / 2, n) / in_rms);
            CAPTURE(amplitude, drive, change, distortion);
            CHECK(std::fabs(change) < 1.0);
            if (amplitude >= 0.25f && drive == 1.0f) {
                CHECK(distortion > -30.0);
            }
        }
    }
}

TEST_CASE("lofi: hiss reaches -30 dBFS, its own on each side", "[fx][lofi]")
{
    constexpr std::size_t n = 96000;
    const auto level = [&](float hiss, double& left_db, double& right_db, double& correlation) {
        auto e = lofi(params({{L::hiss, hiss}}));
        std::vector<float> l(n, 0.0f);
        std::vector<float> r(n, 0.0f);
        run(*e, l, r);
        left_db = db(rms(l, 4800, n));
        right_db = db(rms(r, 4800, n));
        double lr = 0.0;
        for (std::size_t i = 4800; i < n; ++i) {
            lr += static_cast<double>(l[i]) * r[i];
        }
        correlation = lr / static_cast<double>(n - 4800) / (rms(l, 4800, n) * rms(r, 4800, n));
    };
    double l = 0.0;
    double r = 0.0;
    double c = 0.0;
    level(1.0f, l, r, c);
    CAPTURE(l, r, c);
    CHECK(l == Catch::Approx(-30.0).margin(0.5));
    CHECK(r == Catch::Approx(-30.0).margin(0.5));
    CHECK(std::fabs(c) < 0.05);
    level(0.5f, l, r, c);
    CAPTURE(l);
    CHECK(l == Catch::Approx(-30.0 + 40.0 * std::log10(0.5)).margin(0.5)); // hiss^2: -42 dB
    level(0.0f, l, r, c);
    CHECK(l < -300.0); // none at all
}

TEST_CASE("lofi: crackle's density and level rise with CRACKLE", "[fx][lofi]")
{
    constexpr std::size_t n = 48000 * 10;
    const auto measure = [&](float crackle, double& per_second, double& peak) {
        auto e = lofi(params({{L::crackle, crackle}}), 3);
        std::vector<float> l(n, 0.0f);
        std::vector<float> r(n, 0.0f);
        run(*e, l, r);
        constexpr float threshold = 0.004f;
        int onsets = 0;
        peak = 0.0;
        for (std::size_t i = 1; i < n; ++i) {
            const float a = std::fabs(l[i]);
            if (a > threshold && std::fabs(l[i - 1]) <= threshold) {
                ++onsets;
            }
            peak = std::max(peak, static_cast<double>(a));
        }
        per_second = static_cast<double>(onsets) / (static_cast<double>(n) / rate);
    };
    double d0 = 0.0;
    double p0 = 0.0;
    measure(0.0f, d0, p0);
    CHECK(d0 == 0.0);
    CHECK(p0 == 0.0);
    double prev_density = 0.0;
    double prev_peak = 0.0;
    for (const float c : {0.25f, 0.5f, 1.0f}) {
        double d = 0.0;
        double p = 0.0;
        measure(c, d, p);
        CAPTURE(c, d, p);
        CHECK(d > 1.5 * prev_density);
        CHECK(p > prev_peak);
        CHECK(p < 1.0);
        prev_density = d;
        prev_peak = p;
    }
    CHECK(prev_density > 100.0); // CRACKLE 1: about 200 clicks a second
}

TEST_CASE("lofi: the band filters' corners", "[fx][lofi]")
{
    // LOW-PASS 1 = 1 kHz, 12 dB / octave Butterworth: -3 dB at the corner.
    CHECK(sine_gain_db(params({{L::low_pass, 1.0f}}), 1000.0) == Catch::Approx(-3.0).margin(0.3));
    CHECK(sine_gain_db(params({{L::low_pass, 1.0f}}), 250.0) == Catch::Approx(0.0).margin(0.3));
    CHECK(sine_gain_db(params({{L::low_pass, 1.0f}}), 4000.0) == Catch::Approx(-24.5).margin(1.5));
    // Half way: 20 kHz / sqrt(20), about 4.5 kHz.
    CHECK(sine_gain_db(params({{L::low_pass, 0.5f}}), L::low_pass_hz(0.5f)) == Catch::Approx(-3.0).margin(0.3));
    // HIGH-PASS 1 = 1 kHz.
    CHECK(sine_gain_db(params({{L::high_pass, 1.0f}}), 1000.0) == Catch::Approx(-3.0).margin(0.3));
    CHECK(sine_gain_db(params({{L::high_pass, 1.0f}}), 4000.0) == Catch::Approx(0.0).margin(0.3));
    CHECK(sine_gain_db(params({{L::high_pass, 1.0f}}), 250.0) == Catch::Approx(-24.0).margin(1.5));
    CHECK(sine_gain_db(params({{L::high_pass, 0.5f}}), L::high_pass_hz(0.5f)) == Catch::Approx(-3.0).margin(0.3));
    // Both: a phone's band.
    const auto phone = params({{L::low_pass, 0.75f}, {L::high_pass, 0.8f}});
    CHECK(sine_gain_db(phone, 1500.0) > -1.5);
    CHECK(sine_gain_db(phone, 100.0) < -20.0);
    CHECK(sine_gain_db(phone, 12000.0) < -20.0);
    // Open: nothing changes, even at 18 kHz.
    CHECK(sine_gain_db(params({}), 18000.0) == Catch::Approx(0.0).margin(0.01));
}

TEST_CASE("lofi: AGE turns every part up together, monotonically", "[fx][lofi]")
{
    // AGE's own share of each part rises with AGE, and stacks on the part.
    for (std::size_t i = 1; i < pun::engine::effect_param_count; ++i) {
        float prev = -1.0f;
        for (int k = 0; k <= 20; ++k) {
            const float a = static_cast<float>(k) / 20.0f;
            const float v = L::effective(i, 0.0f, a);
            CHECK(v >= prev);
            CHECK(L::effective(i, 0.3f, a) >= v);
            prev = v;
        }
        CHECK(L::effective(i, 0.0f, 0.0f) == 0.0f);
        CHECK(L::effective(i, 0.0f, 1.0f) > 0.25f);
        CHECK(L::effective(i, 0.9f, 1.0f) == 1.0f); // clamped
    }

    // Heard: the noise in silence and the change to a low sine both rise.
    constexpr std::size_t n = 96000;
    double prev_noise = -1.0;
    double prev_change = -1.0;
    for (const float age : {0.0f, 0.25f, 0.5f, 0.75f, 1.0f}) {
        auto quiet = lofi(params({{L::age, age}}), 21);
        std::vector<float> l(n, 0.0f);
        std::vector<float> r(n, 0.0f);
        run(*quiet, l, r);
        const double noise_rms = rms(l, 4800, n);

        auto tone = lofi(params({{L::age, age}}), 21);
        const std::vector<float> in = sine(100.0, 0.3f, n);
        std::vector<float> tl = in;
        std::vector<float> tr = in;
        run(*tone, tl, tr);
        std::vector<float> residual(n, 0.0f);
        for (std::size_t i = 96; i < n; ++i) {
            residual[i] = tl[i] - in[i - 96];
        }
        const double change = rms(residual, 24000, n);
        CAPTURE(age, db(noise_rms), db(change));
        if (age == 0.0f) {
            CHECK(noise_rms == 0.0);
            CHECK(change == 0.0);
        } else {
            CHECK(noise_rms > prev_noise);
            CHECK(change > prev_change);
        }
        prev_noise = noise_rms;
        prev_change = change;
    }
}

TEST_CASE("lofi: seeded, so renders repeat exactly; seeds differ by track and slot", "[fx][lofi]")
{
    constexpr std::size_t n = 48000;
    const auto render_with = [&](L& e) {
        std::vector<float> l = sine(330.0, 0.4f, n);
        std::vector<float> r = noise(n, 5, 0.2f);
        run(e, l, r);
        l.insert(l.end(), r.begin(), r.end());
        return l;
    };
    const auto aged = params({{L::age, 1.0f}, {L::crackle, 0.5f}});
    auto a = lofi(aged, 7);
    auto b = lofi(aged, 7);
    auto c = lofi(aged, 8);
    const auto first = render_with(*a);
    CHECK(first == render_with(*b));
    CHECK(first != render_with(*c));
    a->reset(); // starts afresh, the same sequence again
    CHECK(render_with(*a) == first);

    // The chain seeds each unit from its seed (the track) and the slot.
    pun::engine::FxChain t0(16, 0);
    pun::engine::FxChain t0_again(16, 0);
    pun::engine::FxChain t1(16, 1);
    for (auto* chain : {&t0, &t0_again, &t1}) {
        chain->prepare(rate, block, 960);
        REQUIRE(chain->set(0, EffectType::lofi));
        REQUIRE(chain->set(1, EffectType::lofi));
    }
    const auto seed_of = [](pun::engine::FxChain& chain, std::size_t slot, int instance) {
        return static_cast<L&>(*chain.unit(slot)->instance[instance]).seed_value();
    };
    CHECK(seed_of(t0, 0, 0) == seed_of(t0_again, 0, 0));
    CHECK(seed_of(t0, 0, 0) == seed_of(t0, 0, 1));
    CHECK(seed_of(t0, 0, 0) != seed_of(t0, 1, 0));
    CHECK(seed_of(t0, 0, 0) != seed_of(t1, 0, 0));

    // Two engines, the same set: the same samples, bit for bit.
    const auto engine_render = [] {
        auto engine = std::make_unique<Engine>(manual_config());
        engine->prepare(rate, block);
        engine->publish(0, pun::test::sampler_snapshot(pun::test::sine_sample(220.0, rate, 2.0, 0.3), 60,
                                                       pun::test::instant_envelope()));
        REQUIRE(engine->set_track_fx(0, 0, EffectType::lofi));
        REQUIRE(engine->set_track_fx_param(0, 0, L::age, 0.9f));
        REQUIRE(engine->push_command(Command::make_note_on(60, 1.0f, 0, 0)));
        std::vector<float> out;
        std::vector<float> l;
        std::vector<float> r;
        for (int round = 0; round < 200; ++round) {
            render(*engine, l, r);
            out.insert(out.end(), l.begin(), l.end());
            out.insert(out.end(), r.begin(), r.end());
        }
        return out;
    };
    const auto one = engine_render();
    CHECK(one == engine_render());
}

TEST_CASE("lofi: copy_state_from continues identically", "[fx][lofi]")
{
    const auto aged = params({{L::age, 0.8f}, {L::wow, 0.4f}, {L::crackle, 0.6f}});
    auto a = lofi(aged, 4);
    std::vector<float> l = sine(440.0, 0.5f, block * 40);
    std::vector<float> r = l;
    run(*a, l, r);
    auto b = lofi(aged, 99);
    b->copy_state_from(*a);
    std::vector<float> la = sine(523.0, 0.5f, block * 40);
    std::vector<float> ra = la;
    std::vector<float> lb = la;
    std::vector<float> rb = la;
    run(*a, la, ra);
    run(*b, lb, rb);
    CHECK(la == lb);
    CHECK(ra == rb);
}

TEST_CASE("lofi: its parameters are modulatable in a chain", "[fx][lofi][modulation]")
{
    // A modulation sum of 1 on AGE: hiss in silence (the base is 0).
    pun::engine::FxChain chain(16, 0);
    pun::engine::FxScratch scratch;
    scratch.prepare(block);
    chain.prepare(rate, block, 960);
    REQUIRE(chain.set(0, EffectType::lofi));
    std::vector<float> mod(pun::engine::fx_mod_size, 0.0f);
    const auto level = [&](bool modulated) {
        double sum = 0.0;
        for (int b = 0; b < 200; ++b) {
            std::vector<float> l(block, 0.0f);
            std::vector<float> r(block, 0.0f);
            (void)chain.process(l.data(), r.data(), block, true, scratch, {}, modulated ? mod.data() : nullptr);
            if (b >= 100) {
                sum += rms(l, 0, block);
            }
        }
        return sum / 100.0;
    };
    CHECK(level(false) == 0.0);
    mod[L::age] = 1.0f;
    CHECK(db(level(true)) > -50.0);
}

TEST_CASE("lofi: running in every slot doesn't allocate or lock on the audio thread",
          "[fx][lofi][engine][realtime][rt-guard]")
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
                REQUIRE(engine.set_track_fx(t, s, EffectType::lofi));
            }
        }
        std::vector<float> l;
        std::vector<float> r;
        for (int round = 0; round < 40; ++round) {
            for (std::size_t t = 0; t < engine.track_count(); ++t) {
                const auto k = static_cast<std::size_t>(round * 5 + static_cast<int>(t) * 3);
                (void)engine.set_track_fx_param(t, k % 4, k % 8, static_cast<float>(k % 5) * 0.25f);
                (void)engine.set_track_fx_param(t, (k + 2) % 4, (k + 3) % 8, static_cast<float>(k % 3) * 0.5f);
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

// Example renders to listen to (hidden; run by hand with
// PUN_LOFI_WAV_DIR set): a short synthetic phrase, dry and through LO-FI.
TEST_CASE("lofi: example renders", "[.][lofi-examples]")
{
#ifdef _MSC_VER
    char* value = nullptr;
    std::size_t size = 0;
    std::string dir;
    if (_dupenv_s(&value, &size, "PUN_LOFI_WAV_DIR") == 0 && value != nullptr) {
        dir = value;
        std::free(value);
    }
#else
    const char* value = std::getenv("PUN_LOFI_WAV_DIR");
    const std::string dir = value != nullptr ? value : "";
#endif
    if (dir.empty()) {
        SUCCEED("PUN_LOFI_WAV_DIR not set");
        return;
    }
    constexpr std::size_t n = 48000 * 8;
    std::vector<float> phrase(n, 0.0f);
    const double notes[] = {261.63, 329.63, 392.0, 493.88, 440.0, 349.23, 293.66, 392.0};
    for (std::size_t k = 0; k < 16; ++k) {
        const double f = notes[k % 8] * (k >= 8 ? 0.5 : 1.0);
        const std::size_t start = k * 24000;
        for (std::size_t i = start; i < n; ++i) {
            const double t = static_cast<double>(i - start) / rate;
            const double env = std::exp(-t * 3.0);
            if (env < 1e-4) {
                break;
            }
            double v = 0.0;
            for (int h = 1; h <= 6; ++h) {
                v += std::sin(2.0 * pi * f * h * t) / (h * h);
            }
            phrase[i] += static_cast<float>(0.18 * env * v);
        }
    }
    struct Example {
        const char* name;
        EffectParams p;
    };
    const Example examples[] = {
        {"lofi-dry.wav", params({})},
        {"lofi-age-30.wav", params({{L::age, 0.3f}})},
        {"lofi-age-70.wav", params({{L::age, 0.7f}})},
        {"lofi-age-100.wav", params({{L::age, 1.0f}})},
        {"lofi-wow-flutter.wav", params({{L::wow, 1.0f}, {L::flutter, 1.0f}})},
        {"lofi-radio.wav", params({{L::drive, 0.6f}, {L::low_pass, 0.7f}, {L::high_pass, 0.75f}, {L::hiss, 0.4f}})},
        {"lofi-vinyl.wav", params({{L::crackle, 0.7f}, {L::hiss, 0.3f}, {L::wow, 0.3f}, {L::low_pass, 0.3f}})},
    };
    for (const auto& ex : examples) {
        auto e = lofi(ex.p, 1);
        pun::test::AudioBuffer out(rate, 2, n);
        out.channels[0] = phrase;
        out.channels[1] = phrase;
        run(*e, out.channels[0], out.channels[1]);
        pun::test::write_wav(std::filesystem::path(dir) / ex.name, out);
    }
    SUCCEED("written");
}
