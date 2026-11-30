// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The pack builder's synthesis voices and lo-fi chain (issue #254, ADR
// 0297): each deterministic (the same seed, the same samples), at its level,
// FM and the plucked string in tune, the drums' round robins different, the
// noise beds loopable without a seam, and the lo-fi chain doing what it says
// (the bandwidth after resampling, aliasing through a gentle filter, the
// bit depth's noise floor, wow, the low-pass, the noise's level).

#include "instrument_dsp.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdint>
#include <numbers>
#include <optional>
#include <span>
#include <vector>

namespace in = pun::instruments;

namespace {

constexpr double rate = 44100.0;
constexpr double two_pi = 2.0 * std::numbers::pi;

double rms(std::span<const float> x)
{
    double s = 0.0;
    for (const float v : x) {
        s += static_cast<double>(v) * v;
    }
    return x.empty() ? 0.0 : std::sqrt(s / static_cast<double>(x.size()));
}

double rms_db(const std::vector<float>& x, double from_s, double to_s)
{
    const auto a = std::min(x.size(), static_cast<std::size_t>(from_s * rate));
    const auto b = std::min(x.size(), static_cast<std::size_t>(to_s * rate));
    return in::db_of_gain(rms(std::span<const float>(x.data() + a, b - a)));
}

double max_diff(const std::vector<float>& a, const std::vector<float>& b)
{
    double d = a.size() == b.size() ? 0.0 : 1e9;
    for (std::size_t i = 0; i < std::min(a.size(), b.size()); ++i) {
        d = std::max(d, static_cast<double>(std::abs(a[i] - b[i])));
    }
    return d;
}

void fft(std::vector<std::complex<double>>& a)
{
    const std::size_t n = a.size();
    for (std::size_t i = 1, j = 0; i < n; ++i) {
        std::size_t bit = n >> 1;
        for (; (j & bit) != 0; bit >>= 1) {
            j ^= bit;
        }
        j ^= bit;
        if (i < j) {
            std::swap(a[i], a[j]);
        }
    }
    for (std::size_t len = 2; len <= n; len <<= 1) {
        const std::complex<double> w = std::polar(1.0, -two_pi / static_cast<double>(len));
        for (std::size_t i = 0; i < n; i += len) {
            std::complex<double> wk(1.0, 0.0);
            for (std::size_t k = 0; k < len / 2; ++k) {
                const auto u = a[i + k];
                const auto v = a[i + k + len / 2] * wk;
                a[i + k] = u + v;
                a[i + k + len / 2] = u - v;
                wk *= w;
            }
        }
    }
}

// The mean power density (dB) of x between lo_hz and hi_hz: Hann-windowed
// 8192-point spectra, averaged.
double band_db(const std::vector<float>& x, double lo_hz, double hi_hz)
{
    constexpr std::size_t n = 8192;
    std::vector<double> power(n / 2, 0.0);
    std::size_t windows = 0;
    for (std::size_t at = 0; at + n <= x.size(); at += n / 2) {
        std::vector<std::complex<double>> a(n);
        for (std::size_t i = 0; i < n; ++i) {
            const double w = 0.5 - 0.5 * std::cos(two_pi * static_cast<double>(i) / static_cast<double>(n));
            a[i] = x[at + i] * w;
        }
        fft(a);
        for (std::size_t k = 0; k < n / 2; ++k) {
            power[k] += std::norm(a[k]);
        }
        ++windows;
    }
    double sum = 0.0;
    std::size_t bins = 0;
    for (std::size_t k = 0; k < n / 2; ++k) {
        const double hz = static_cast<double>(k) * rate / static_cast<double>(n);
        if (hz >= lo_hz && hz <= hi_hz) {
            sum += power[k];
            ++bins;
        }
    }
    return 10.0 * std::log10(sum / static_cast<double>(std::max<std::size_t>(1, bins * windows)) + 1e-30);
}

in::Audio sine(double hz, double amplitude, double seconds)
{
    in::Audio a;
    a.rate = rate;
    const auto n = static_cast<std::size_t>(seconds * rate);
    a.channels.assign(1, std::vector<float>(n));
    for (std::size_t i = 0; i < n; ++i) {
        a.channels[0][i] = static_cast<float>(amplitude * std::sin(two_pi * hz * static_cast<double>(i) / rate));
    }
    return a;
}

in::Audio white(double seconds, std::uint64_t seed, double amplitude = 0.5)
{
    in::Rng rng(seed);
    in::Audio a;
    a.rate = rate;
    const auto n = static_cast<std::size_t>(seconds * rate);
    a.channels.assign(1, std::vector<float>(n));
    for (auto& v : a.channels[0]) {
        v = static_cast<float>(amplitude * rng.bipolar());
    }
    return a;
}

in::FmSettings electric_piano()
{
    in::FmSettings s;
    in::FmOperator carrier;
    carrier.ratio = 1.0;
    carrier.level = 1.0;
    carrier.velocity = 1.0;
    carrier.env = {1.0, 900.0, 0.0, 50.0};
    in::FmOperator mod;
    mod.ratio = 1.0;
    mod.level = 1.6;
    mod.velocity = 0.7;
    mod.to = 0;
    mod.env = {1.0, 300.0, 0.1, 200.0};
    in::FmOperator tine;
    tine.ratio = 14.0;
    tine.level = 0.6;
    tine.to = 0;
    tine.env = {0.5, 30.0, 0.0, 50.0};
    s.operators = {carrier, mod, tine};
    s.seconds = 1.5;
    s.hold_seconds = 1.2;
    return s;
}

std::optional<double> cents_at(const std::vector<float>& x, double hz, double from_s = 0.1, double length_s = 0.4)
{
    const auto from = static_cast<std::size_t>(from_s * rate);
    const auto n = std::min(x.size() - from, static_cast<std::size_t>(length_s * rate));
    return in::pitch_cents_near(std::span<const float>(x.data() + from, n), rate, hz);
}

} // namespace

TEST_CASE("pack builder FM voice is deterministic, in tune, and under full scale", "[instruments]")
{
    const in::FmSettings s = electric_piano();
    for (const double hz : {110.0, 261.63, 440.0, 880.0}) {
        const in::Audio a = in::synth_fm(s, hz, rate);
        REQUIRE(a.channel_count() == 1);
        CHECK(a.frames() == static_cast<std::int64_t>(1.5 * rate));
        CHECK(in::peak(a) <= 1.0f);
        CHECK(in::peak(a) > 0.3f);
        const auto c = cents_at(a.channels[0], hz);
        REQUIRE(c);
        CHECK(std::abs(*c) < 3.0);
        CHECK(max_diff(a.channels[0], in::synth_fm(s, hz, rate).channels[0]) == 0.0);
    }
    // Velocity: the carrier's level follows it (a soft note ~10 dB down).
    in::FmSettings soft = s;
    soft.velocity = 0.3;
    const double loud_db = rms_db(in::synth_fm(s, 220.0, rate).channels[0], 0.0, 0.5);
    const double soft_db = rms_db(in::synth_fm(soft, 220.0, rate).channels[0], 0.0, 0.5);
    CHECK(loud_db - soft_db > 8.0);
    CHECK(loud_db - soft_db < 13.0);
    // The note's end releases it: quiet by the end.
    const in::Audio a = in::synth_fm(s, 220.0, rate);
    CHECK(rms_db(a.channels[0], 1.45, 1.48) < rms_db(a.channels[0], 0.0, 0.2) - 30.0);
    // 2-4 operators, each modulating a lower one.
    in::FmSettings one = s;
    one.operators.resize(1);
    CHECK_THROWS(in::synth_fm(one, 220.0, rate));
    in::FmSettings loop = s;
    loop.operators[1].to = 1;
    CHECK_THROWS(in::synth_fm(loop, 220.0, rate));
}

TEST_CASE("pack builder plucked string is in tune, decays and peaks at its velocity", "[instruments]")
{
    in::PluckSettings s;
    s.seconds = 2.0;
    s.decay_seconds = 1.0;
    for (const double hz : {82.41, 110.0, 220.0, 440.0, 659.26}) {
        const in::Audio a = in::synth_pluck(s, hz, rate);
        const auto c = cents_at(a.channels[0], hz);
        REQUIRE(c);
        CHECK(std::abs(*c) < 4.0);
        CHECK(in::peak(a) == Catch::Approx(0.9).margin(1e-4));
        // The fundamental 60 dB down in decay_seconds: the tail far under the start.
        CHECK(rms_db(a.channels[0], 1.6, 1.9) < rms_db(a.channels[0], 0.0, 0.3) - 40.0);
    }
    CHECK(max_diff(in::synth_pluck(s, 220.0, rate).channels[0], in::synth_pluck(s, 220.0, rate).channels[0]) == 0.0);
    in::PluckSettings other = s;
    other.seed = 2;
    CHECK(max_diff(in::synth_pluck(s, 220.0, rate).channels[0], in::synth_pluck(other, 220.0, rate).channels[0]) >
          0.01);
    // Velocity: the peak at 0.9 x velocity.
    in::PluckSettings soft = s;
    soft.velocity = 0.5;
    CHECK(in::peak(in::synth_pluck(soft, 220.0, rate)) == Catch::Approx(0.45).margin(1e-4));
    // Muted: gone long before the open string.
    in::PluckSettings muted = s;
    muted.muted = true;
    const in::Audio open_note = in::synth_pluck(s, 110.0, rate);
    const in::Audio muted_note = in::synth_pluck(muted, 110.0, rate);
    CHECK(rms_db(muted_note.channels[0], 0.4, 0.6) < rms_db(open_note.channels[0], 0.4, 0.6) - 20.0);
    const auto c = cents_at(muted_note.channels[0], 110.0, 0.02, 0.15);
    REQUIRE(c);
    CHECK(std::abs(*c) < 6.0);
}

TEST_CASE("pack builder drum voices sound, peak at 1, decay, and vary by seed", "[instruments]")
{
    for (const char* name : {"kick", "snare", "hat", "tom", "rim", "clap", "shaker"}) {
        INFO(name);
        const auto kind = in::drum_kind_of(name);
        REQUIRE(kind);
        in::DrumSettings s;
        s.kind = *kind;
        const in::Audio a = in::synth_drum(s, rate);
        CHECK(in::peak(a) == Catch::Approx(1.0).margin(1e-4));
        const auto n = static_cast<double>(a.frames()) / rate;
        CHECK(rms_db(a.channels[0], 0.8 * n, n) < rms_db(a.channels[0], 0.0, 0.2 * n) - 25.0);
        CHECK(max_diff(a.channels[0], in::synth_drum(s, rate).channels[0]) == 0.0);
        // Round robins: the same settings with other seeds differ, their
        // levels within the variation's 1.5 dB.
        s.variation = 0.5;
        std::vector<in::Audio> hits;
        for (std::uint64_t seed = 1; seed <= 3; ++seed) {
            s.seed = seed;
            hits.push_back(in::synth_drum(s, rate));
            CHECK(in::db_of_gain(in::peak(hits.back())) <= 1e-6);
            CHECK(in::db_of_gain(in::peak(hits.back())) >= -1.5);
        }
        CHECK(max_diff(hits[0].channels[0], hits[1].channels[0]) > 0.01);
        CHECK(max_diff(hits[1].channels[0], hits[2].channels[0]) > 0.01);
    }
    CHECK_FALSE(in::drum_kind_of("cowbell"));
    // An open hat: a hat with a long decay.
    in::DrumSettings closed;
    closed.kind = in::DrumKind::hat;
    in::DrumSettings open = closed;
    open.decay = 8.0;
    CHECK(rms_db(in::synth_drum(open, rate).channels[0], 0.15, 0.25) >
          rms_db(in::synth_drum(closed, rate).channels[0], 0.15, 0.25) + 20.0);
}

TEST_CASE("pack builder noise beds are stereo and loop without a seam", "[instruments]")
{
    for (const char* name : {"crackle", "hiss", "rain", "static"}) {
        INFO(name);
        const auto kind = in::bed_kind_of(name);
        REQUIRE(kind);
        in::BedSettings s;
        s.kind = *kind;
        s.seconds = 3.5;
        const in::Audio raw = in::synth_bed(s, rate);
        REQUIRE(raw.channel_count() == 2);
        CHECK(in::peak(raw) == Catch::Approx(0.9).margin(1e-4));
        CHECK(max_diff(raw.channels[1], in::synth_bed(s, rate).channels[1]) == 0.0);
        CHECK(max_diff(raw.channels[0], raw.channels[1]) > 0.01); // width 1: two channels

        const auto length = static_cast<std::int64_t>(3.0 * rate);
        const auto blend = static_cast<std::int64_t>(0.5 * rate);
        const auto pre = static_cast<std::int64_t>(0.1 * rate);
        const in::LoopedAudio looped = in::make_loopable(raw, length, blend, pre);
        CHECK(looped.loop_start == pre);
        CHECK(looped.loop_end == pre + length);
        REQUIRE(looped.audio.frames() == pre + length);
        // The engine's X-Fade blends [end - X, end) into [start - X, start):
        // here the same frames, for any X up to `pre`.
        for (const auto& c : looped.audio.channels) {
            for (std::int64_t i = 0; i < pre; ++i) {
                REQUIRE(c[static_cast<std::size_t>(looped.loop_end - pre + i)] ==
                        c[static_cast<std::size_t>(looped.loop_start - pre + i)]);
            }
        }
        // Played round the loop three times, the wraps don't show: its click
        // score and level ripple no worse than the bed's own over as long.
        std::vector<float> played;
        const auto& c0 = looped.audio.channels[0];
        for (int pass = 0; pass < 3; ++pass) {
            played.insert(played.end(), c0.begin() + looped.loop_start, c0.begin() + looped.loop_end);
        }
        in::BedSettings longer = s;
        longer.seconds = 9.0;
        const in::Audio own = in::synth_bed(longer, rate);
        const auto n = static_cast<std::int64_t>(played.size());
        CHECK(in::click_score_db(played, rate, 0, n) <= in::click_score_db(own.channels[0], rate, 0, n) + 3.0);
        if (*kind == in::BedKind::hiss || *kind == in::BedKind::rain) {
            CHECK(in::ripple_db(played, rate, 0, n, 200.0) <= in::ripple_db(own.channels[0], rate, 0, n, 200.0) + 1.5);
        }
    }
    CHECK_FALSE(in::bed_kind_of("wind"));
    // Width 0: both channels the same.
    in::BedSettings mono;
    mono.seconds = 1.0;
    mono.width = 0.0;
    const in::Audio m = in::synth_bed(mono, rate);
    CHECK(max_diff(m.channels[0], m.channels[1]) == 0.0);
}

TEST_CASE("pack builder lo-fi chain: resampling down limits the bandwidth", "[instruments]")
{
    in::LofiChain c;
    c.rate_hz = 22050.0;
    in::Audio a = white(3.0, 7);
    const double in_high = band_db(a.channels[0], 13000.0, 20000.0);
    in::apply_lofi(a, c);
    REQUIRE(a.frames() == static_cast<std::int64_t>(3.0 * rate));
    const double pass = band_db(a.channels[0], 1000.0, 8000.0);
    const double high = band_db(a.channels[0], 13000.0, 20000.0);
    CHECK(pass > in_high - 3.0); // the passband kept
    CHECK(high < pass - 50.0);   // nothing past the low rate's Nyquist (11 kHz)
    // Holding each sample instead leaves its images.
    in::LofiChain held = c;
    held.hold = true;
    in::Audio h = white(3.0, 7);
    in::apply_lofi(h, held);
    CHECK(band_db(h.channels[0], 13000.0, 20000.0) > high + 20.0);
}

TEST_CASE("pack builder lo-fi chain: a gentle sampler filter lets aliasing through", "[instruments]")
{
    // A 15 kHz tone at a 22.05 kHz rate aliases to 7.05 kHz.
    const auto alias_db = [](int order) {
        in::LofiChain c;
        c.rate_hz = 22050.0;
        c.filter_order = order;
        in::Audio a = sine(15000.0, 0.5, 2.0);
        in::apply_lofi(a, c);
        return band_db(a.channels[0], 7000.0, 7100.0) - band_db(sine(15000.0, 0.5, 2.0).channels[0], 14950.0, 15050.0);
    };
    const double gentle = alias_db(2);
    const double steep = alias_db(8);
    CHECK(gentle > -15.0);
    CHECK(steep < gentle - 10.0);
}

TEST_CASE("pack builder lo-fi chain: the bit depth sets the noise floor", "[instruments]")
{
    for (const int bits : {8, 12, 16}) {
        INFO(bits);
        const in::Audio clean = sine(997.0, 0.5, 1.0);
        in::Audio a = clean;
        in::LofiChain c;
        c.bits = bits;
        in::apply_lofi(a, c);
        std::vector<float> error(a.channels[0].size());
        for (std::size_t i = 0; i < error.size(); ++i) {
            error[i] = a.channels[0][i] - clean.channels[0][i];
        }
        // A step of 2 / 2^bits: noise at step / sqrt(12).
        const double expected = in::db_of_gain(std::exp2(1 - bits) / std::sqrt(12.0));
        CHECK(in::db_of_gain(rms(error)) == Catch::Approx(expected).margin(1.0));
    }
}

TEST_CASE("pack builder lo-fi chain: saturation, wow, low-pass and noise; seeded", "[instruments]")
{
    // Saturation: a full-scale tone stays under full scale, with harmonics.
    {
        in::Audio a = sine(441.0, 1.0, 1.0);
        in::LofiChain c;
        c.drive_db = 12.0;
        in::apply_lofi(a, c);
        CHECK(in::peak(a) <= 1.001f);
        CHECK(band_db(a.channels[0], 1300.0, 1346.0) - band_db(a.channels[0], 420.0, 460.0) > -30.0);
        const in::Audio clean = sine(441.0, 1.0, 1.0);
        CHECK(band_db(clean.channels[0], 1300.0, 1346.0) - band_db(clean.channels[0], 420.0, 460.0) < -60.0);
    }
    // Wow: the pitch swings by about its depth each way; the onset stays.
    {
        in::Audio a = sine(440.0, 0.5, 3.0);
        in::LofiChain c;
        c.wow_cents = 30.0;
        c.wow_hz = 1.0;
        in::apply_lofi(a, c);
        CHECK(a.channels[0][0] == 0.0f);
        double lo = 0.0;
        double hi = 0.0;
        for (double t = 0.1; t < 2.9; t += 0.05) {
            const auto cents = cents_at(a.channels[0], 440.0, t, 0.03);
            REQUIRE(cents);
            lo = std::min(lo, *cents);
            hi = std::max(hi, *cents);
        }
        CHECK(hi - lo > 45.0);
        CHECK(hi < 40.0);
        CHECK(lo > -40.0);
    }
    // The low-pass: 12 dB an octave past its corner.
    {
        in::Audio a = white(2.0, 3);
        in::LofiChain c;
        c.lowpass_hz = 2000.0;
        in::apply_lofi(a, c);
        CHECK(band_db(a.channels[0], 7000.0, 9000.0) < band_db(a.channels[0], 200.0, 1000.0) - 18.0);
    }
    // Noise at its level, each channel its own; the same seed the same.
    {
        in::Audio a;
        a.rate = rate;
        a.channels.assign(2, std::vector<float>(static_cast<std::size_t>(rate), 0.0f));
        in::LofiChain c;
        c.noise_db = -40.0;
        c.seed = 5;
        in::Audio b = a;
        in::Audio other = a;
        in::apply_lofi(a, c);
        in::apply_lofi(b, c);
        c.seed = 6;
        in::apply_lofi(other, c);
        CHECK(in::db_of_gain(rms(a.channels[0])) == Catch::Approx(-40.0).margin(0.05));
        CHECK(in::db_of_gain(rms(a.channels[1])) == Catch::Approx(-40.0).margin(0.05));
        CHECK(max_diff(a.channels[0], a.channels[1]) > 1e-3);
        CHECK(max_diff(a.channels[0], b.channels[0]) == 0.0);
        CHECK(max_diff(a.channels[0], other.channels[0]) > 1e-3);
    }
    // The whole chain: deterministic.
    {
        in::LofiChain c;
        c.rate_hz = 26000.0;
        c.bits = 12;
        c.drive_db = 6.0;
        c.wow_cents = 10.0;
        c.flutter_cents = 4.0;
        c.lowpass_hz = 9000.0;
        c.noise_db = -60.0;
        CHECK(c.active());
        CHECK_FALSE(in::LofiChain{}.active());
        in::Audio a = sine(330.0, 0.7, 1.0);
        in::Audio b = a;
        in::apply_lofi(a, c);
        in::apply_lofi(b, c);
        CHECK(max_diff(a.channels[0], b.channels[0]) == 0.0);
        CHECK(in::peak(a) < 1.0f);
    }
}
