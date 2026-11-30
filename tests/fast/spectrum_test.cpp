// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The SPECTRUM's analysis model (issue #224, ADR 0249, 0261, 0262): the FFT
// against a plain DFT; known signals (a sine's peak at its frequency and
// level, pink noise flat after the 1/12-octave smoothing, silence at the
// floor); the ballistics (the fall, the peak line's hold and fall); reads
// that overlap, gaps and new rates; the readout's text and note; the taps
// (shared, at most 8, refused adds tried again, ~30 polls a second, moved,
// dropped), over a fake source and over a real engine through the view
// model. The cost of an analysis is a [slow] case.

#include <pun/engine/analysis_tap.hpp>
#include <pun/engine/engine.hpp>
#include <pun/ui/note_name.hpp>
#include <pun/ui/spectrum.hpp>
#include <pun/ui/spectrum_taps.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <span>
#include <vector>

using pun::engine::AnalysisPoint;
using pun::engine::AnalysisRead;
using pun::engine::AnalysisTapId;
using pun::ui::RealFft;
using pun::ui::SpectrumAnalyzer;
using pun::ui::SpectrumTaps;
using pun::ui::spectrum_floor_db;

namespace {

constexpr double rate = 48000.0;
constexpr double bin_hz = rate / 4096.0;

std::vector<float> sine(double hz, double amp, std::size_t n, double sr = rate, std::size_t from = 0)
{
    std::vector<float> v(n);
    for (std::size_t i = 0; i < n; ++i) {
        v[i] = static_cast<float>(amp * std::sin(2.0 * std::numbers::pi * hz * static_cast<double>(from + i) / sr));
    }
    return v;
}

// Feeds `v` as contiguous reads of `chunk` frames, `end` the running count.
std::size_t feed(SpectrumAnalyzer& a, const std::vector<float>& v, std::uint64_t& end, double sr = rate,
                 double now_ms = 0.0, std::size_t chunk = 2048)
{
    std::size_t ran = 0;
    for (std::size_t i = 0; i < v.size(); i += chunk) {
        const std::size_t n = std::min(chunk, v.size() - i);
        end += n;
        ran += a.feed(std::span<const float>(v).subspan(i, n), end, sr, now_ms);
    }
    return ran;
}

std::size_t argmax(std::span<const float> v)
{
    return static_cast<std::size_t>(std::max_element(v.begin(), v.end()) - v.begin());
}

std::size_t nearest_point(const SpectrumAnalyzer& a, double hz)
{
    const double x = pun::ui::spectrum_x(hz);
    return static_cast<std::size_t>(std::lround(x * static_cast<double>(a.points() - 1)));
}

double db(double amp)
{
    return 20.0 * std::log10(amp);
}

// A deterministic white noise in -1..1.
struct Noise {
    std::uint32_t s = 0x12345678u;
    float next() noexcept
    {
        s ^= s << 13;
        s ^= s >> 17;
        s ^= s << 5;
        return static_cast<float>(static_cast<double>(s) / 2147483648.0 - 1.0);
    }
};

// Pink noise: Paul Kellet's filter (accurate to +-0.05 dB above 9.2 Hz at
// 44.1 kHz, the rate it was made for).
std::vector<float> pink(std::size_t n)
{
    Noise w;
    double b0 = 0, b1 = 0, b2 = 0, b3 = 0, b4 = 0, b5 = 0, b6 = 0;
    std::vector<float> v(n);
    for (std::size_t i = 0; i < n; ++i) {
        const double white = w.next();
        b0 = 0.99886 * b0 + white * 0.0555179;
        b1 = 0.99332 * b1 + white * 0.0750759;
        b2 = 0.96900 * b2 + white * 0.1538520;
        b3 = 0.86650 * b3 + white * 0.3104856;
        b4 = 0.55000 * b4 + white * 0.5329522;
        b5 = -0.7616 * b5 - white * 0.0168980;
        v[i] = static_cast<float>(0.1 * (b0 + b1 + b2 + b3 + b4 + b5 + b6 + white * 0.5362));
        b6 = white * 0.115926;
    }
    return v;
}

// The engine side, faked: taps 1, 2, ... (never reused), at most 8 live,
// each reading the same signal from its frame count; refuse: add fails.
struct FakeSource final : pun::ui::AnalysisTapSource {
    struct Tap {
        AnalysisPoint point = AnalysisPoint::main;
        std::size_t track = 0;
        bool live = false;
        std::uint64_t end = 0;
    };
    std::vector<Tap> taps;
    bool refuse = false;
    std::size_t drops = 0;
    double sample_rate = rate;
    double hz = 1000.0;
    double amp = 0.5;

    AnalysisTapId add(AnalysisPoint point, std::size_t track) override
    {
        if (refuse || live() == 8) {
            return {};
        }
        taps.push_back({point, track, true, 0});
        return {static_cast<std::uint32_t>(taps.size())};
    }
    bool drop(AnalysisTapId id) override
    {
        if (!id.valid() || id.value > taps.size() || !taps[id.value - 1].live) {
            return false;
        }
        taps[id.value - 1].live = false;
        ++drops;
        return true;
    }
    AnalysisRead read(AnalysisTapId id, std::span<float> out) override
    {
        if (!id.valid() || id.value > taps.size() || !taps[id.value - 1].live) {
            return {};
        }
        const Tap& t = taps[id.value - 1];
        const std::size_t n = static_cast<std::size_t>(std::min<std::uint64_t>(std::min<std::uint64_t>(out.size(), 16384), t.end));
        const std::vector<float> s = sine(hz, amp, n, sample_rate, static_cast<std::size_t>(t.end - n));
        std::copy(s.begin(), s.end(), out.begin());
        return {static_cast<std::uint32_t>(n), t.end, sample_rate};
    }
    std::size_t live() const
    {
        return static_cast<std::size_t>(std::count_if(taps.begin(), taps.end(), [](const Tap& t) { return t.live; }));
    }
    void run(std::uint64_t frames)
    {
        for (auto& t : taps) {
            if (t.live) {
                t.end += frames;
            }
        }
    }
};

} // namespace

TEST_CASE("spectrum: the real FFT matches a plain DFT", "[spectrum]")
{
    constexpr std::size_t n = 64;
    RealFft fft(n);
    Noise noise;
    std::vector<float> x(n);
    for (auto& v : x) {
        v = noise.next();
    }
    std::vector<std::complex<float>> out(n / 2 + 1);
    std::vector<float> power(n / 2 + 1);
    fft.transform(x, out);
    fft.power(x, power);
    for (std::size_t k = 0; k <= n / 2; ++k) {
        std::complex<double> want{};
        for (std::size_t i = 0; i < n; ++i) {
            const double a = -2.0 * std::numbers::pi * static_cast<double>(k * i) / static_cast<double>(n);
            want += static_cast<double>(x[i]) * std::complex<double>(std::cos(a), std::sin(a));
        }
        CHECK(std::abs(std::complex<double>(out[k]) - want) < 1e-4);
        CHECK(static_cast<double>(power[k]) == Catch::Approx(std::norm(want)).margin(1e-3));
    }
    // The size the analysis uses: a DC of 1 gives X_0 = 4096.
    RealFft big(4096);
    std::vector<float> dc(4096, 1.0f);
    std::vector<float> p(2049);
    big.power(dc, p);
    CHECK(p[0] == Catch::Approx(4096.0 * 4096.0));
    CHECK(p[1] == Catch::Approx(0.0).margin(1e-3));
}

TEST_CASE("spectrum: the log axis and its points", "[spectrum]")
{
    CHECK(pun::ui::spectrum_hz(0.0) == Catch::Approx(20.0));
    CHECK(pun::ui::spectrum_hz(1.0) == Catch::Approx(20000.0));
    CHECK(pun::ui::spectrum_hz(0.5) == Catch::Approx(std::sqrt(20.0 * 20000.0)));
    CHECK(pun::ui::spectrum_x(1000.0) == Catch::Approx(std::log(50.0) / std::log(1000.0)));
    CHECK(pun::ui::spectrum_x(pun::ui::spectrum_hz(0.3)) == Catch::Approx(0.3));
    SpectrumAnalyzer a;
    REQUIRE(a.points() == pun::ui::spectrum_default_points);
    CHECK(a.point_hz(0) == Catch::Approx(20.0));
    CHECK(a.point_hz(a.points() - 1) == Catch::Approx(20000.0));
    SpectrumAnalyzer small(256);
    CHECK(small.points() == 256);
    // Before any frames: the floor, no rate.
    CHECK(a.sample_rate() == 0.0);
    CHECK(a.level_at(0.5) == spectrum_floor_db);
    CHECK(a.peak_at(0.5) == spectrum_floor_db);
}

TEST_CASE("spectrum: a sine peaks at its frequency and level", "[spectrum]")
{
    // Amplitude 0.5: -6.02 dBFS (a full-scale sine reads 0 dB; the Hann
    // window's coherent gain of 0.5 is taken out).
    for (const double hz : {50.0, 100.0, 250.0, 440.0, 1000.0, 1234.5, 3000.0, 5000.0, 9876.0, 12000.0, 18000.0}) {
        CAPTURE(hz);
        SpectrumAnalyzer a;
        std::uint64_t end = 0;
        REQUIRE(feed(a, sine(hz, 0.5, 4096), end) == 1);
        const auto latest = a.latest();
        const std::size_t i = argmax(latest);
        // Within a bin, or a point where points are wider than bins.
        const double spacing = hz * (std::pow(1000.0, 1.0 / static_cast<double>(a.points() - 1)) - 1.0);
        CHECK(std::fabs(a.point_hz(i) - hz) <= std::max(bin_hz, spacing));
        CHECK(latest[i] == Catch::Approx(db(0.5)).margin(0.5));
        // And at the sine's own x (between points).
        CHECK(a.level_at(pun::ui::spectrum_x(hz)) == Catch::Approx(db(0.5)).margin(0.5));
        // The display rose at once to it.
        CHECK(a.levels()[i] == latest[i]);
        CHECK(a.peaks()[i] == latest[i]);
        // An octave away it is far down (Hann's side lobes).
        const std::size_t away = nearest_point(a, hz < 10000.0 ? hz * 2.0 : hz / 2.0);
        CHECK(latest[away] < db(0.5) - 30.0);
    }
    // Full scale reads 0 dB; -60 dB reads -60; at 44.1 and 96 kHz too.
    for (const double amp : {1.0, 0.001}) {
        for (const double sr : {44100.0, 48000.0, 96000.0}) {
            CAPTURE(amp, sr);
            SpectrumAnalyzer a;
            std::uint64_t end = 0;
            REQUIRE(feed(a, sine(1000.0, amp, 4096, sr), end, sr) == 1);
            CHECK(a.sample_rate() == sr);
            CHECK(a.latest()[argmax(a.latest())] == Catch::Approx(db(amp)).margin(0.5));
        }
    }
}

TEST_CASE("spectrum: pink noise reads flat after the 1/12-octave smoothing", "[spectrum]")
{
    // 44.1 kHz, the rate the pink filter was made for. The analyses' power
    // averaged over about 6 s. Flat where 1/12 octave is wider than the
    // 4-bin floor of the smoothing (above about 745 Hz at 44.1 kHz).
    constexpr double sr = 44100.0;
    const std::vector<float> v = pink(std::size_t{1} << 18);
    SpectrumAnalyzer a;
    std::vector<double> sum(a.points(), 0.0);
    std::size_t analyses = 0;
    std::uint64_t end = 0;
    for (std::size_t i = 0; i < v.size(); i += 2048) {
        end += 2048;
        if (a.feed(std::span<const float>(v).subspan(i, 2048), end, sr, 0.0) > 0) {
            for (std::size_t p = 0; p < a.points(); ++p) {
                sum[p] += std::pow(10.0, static_cast<double>(a.latest()[p]) / 10.0);
            }
            ++analyses;
        }
    }
    REQUIRE(analyses == 127);
    std::vector<double> level(a.points());
    for (std::size_t p = 0; p < a.points(); ++p) {
        level[p] = 10.0 * std::log10(sum[p] / static_cast<double>(analyses));
    }
    double mean = 0.0;
    std::size_t n = 0;
    double lo_band = 0.0, hi_band = 0.0;
    std::size_t lo_n = 0, hi_n = 0;
    for (std::size_t p = 0; p < a.points(); ++p) {
        const double hz = a.point_hz(p);
        if (hz >= 1000.0 && hz <= 16000.0) {
            mean += level[p];
            ++n;
        }
        if (hz >= 1000.0 && hz <= 2000.0) {
            lo_band += level[p];
            ++lo_n;
        }
        if (hz >= 8000.0 && hz <= 16000.0) {
            hi_band += level[p];
            ++hi_n;
        }
    }
    mean /= static_cast<double>(n);
    for (std::size_t p = 0; p < a.points(); ++p) {
        const double hz = a.point_hz(p);
        if (hz >= 1000.0 && hz <= 16000.0) {
            CAPTURE(hz, level[p], mean);
            CHECK(std::fabs(level[p] - mean) <= 1.5);
        }
    }
    // No tilt: the octave 1-2 kHz and the octave 8-16 kHz agree.
    CHECK(std::fabs(lo_band / static_cast<double>(lo_n) - hi_band / static_cast<double>(hi_n)) <= 0.75);
    // Below the 4-bin floor it rises (3 dB/oct, the FFT's resolution).
    CHECK(level[nearest_point(a, 100.0)] > mean + 3.0);
}

TEST_CASE("spectrum: silence sits at the floor", "[spectrum]")
{
    SpectrumAnalyzer a;
    std::uint64_t end = 0;
    CHECK(feed(a, std::vector<float>(8192, 0.0f), end) == 3); // 4096, then every 2048
    for (std::size_t p = 0; p < a.points(); ++p) {
        CHECK(a.latest()[p] == spectrum_floor_db);
        CHECK(a.levels()[p] == spectrum_floor_db);
        CHECK(a.peaks()[p] == spectrum_floor_db);
    }
    CHECK_FALSE(a.advance(0.0));
    CHECK_FALSE(a.advance(100.0)); // nothing moves
    // A sine at -100 dB is below the floor too.
    SpectrumAnalyzer b;
    end = 0;
    feed(b, sine(1000.0, 1e-5, 4096), end);
    CHECK(b.latest()[argmax(b.latest())] == spectrum_floor_db);
}

TEST_CASE("spectrum: ballistics: rise at once, fall 20 dB/s, peak held 1 s then 10 dB/s", "[spectrum]")
{
    SpectrumAnalyzer a;
    std::uint64_t end = 0;
    feed(a, sine(1000.0, 0.5, 4096), end, rate, 0.0);
    CHECK(a.advance(0.0)); // the clock starts; the analysis rose
    const std::size_t i = argmax(a.levels());
    const float top = a.levels()[i];
    REQUIRE(top == Catch::Approx(db(0.5)).margin(0.5));

    // Silence from here: a whole window of it.
    feed(a, std::vector<float>(6144, 0.0f), end, rate, 0.0);
    CHECK(a.latest()[i] == spectrum_floor_db);
    CHECK(a.levels()[i] == top); // no fall until the clock moves

    CHECK(a.advance(250.0));
    CHECK(a.levels()[i] == Catch::Approx(top - 5.0f).margin(0.01));
    CHECK(a.peaks()[i] == top); // held
    a.advance(1000.0);
    CHECK(a.levels()[i] == Catch::Approx(top - 20.0f).margin(0.01));
    CHECK(a.peaks()[i] == top); // still held, 1 s after its last rise
    a.advance(1500.0);
    CHECK(a.levels()[i] == Catch::Approx(top - 30.0f).margin(0.01));
    CHECK(a.peaks()[i] == Catch::Approx(top - 5.0f).margin(0.01)); // 10 dB/s
    a.advance(2000.0);
    CHECK(a.peaks()[i] == Catch::Approx(top - 10.0f).margin(0.01));
    a.advance(20000.0);
    CHECK(a.levels()[i] == spectrum_floor_db);
    CHECK(a.peaks()[i] == spectrum_floor_db);
    CHECK_FALSE(a.advance(20100.0)); // at the floor: nothing moves

    // Rises at once again (no advance needed), the peak with it.
    feed(a, sine(1000.0, 0.5, 4096), end, rate, 20100.0);
    CHECK(a.levels()[i] == Catch::Approx(top).margin(0.01));
    CHECK(a.peaks()[i] == Catch::Approx(top).margin(0.01));

    // A quieter sound: the level falls at 20 dB/s down to it, not below.
    feed(a, sine(1000.0, 0.05, 8192), end, rate, 20100.0);
    const float quiet = a.latest()[i];
    CHECK(quiet == Catch::Approx(db(0.05)).margin(0.5));
    a.advance(20100.0);
    a.advance(20600.0);
    CHECK(a.levels()[i] == Catch::Approx(top - 10.0f).margin(0.01));
    a.advance(22100.0);
    CHECK(a.levels()[i] == quiet);
    // The peak: held to 21100, then 10 dB/s.
    CHECK(a.peaks()[i] == Catch::Approx(top - 10.0f).margin(0.01));
    a.advance(30000.0);
    CHECK(a.peaks()[i] == quiet);

    // A steady sound keeps its peak on the level (the hold renews).
    SpectrumAnalyzer s;
    end = 0;
    for (int k = 0; k < 40; ++k) {
        feed(s, sine(1000.0, 0.5, 2048, rate, static_cast<std::size_t>(end)), end, rate, 50.0 * k);
        s.advance(50.0 * k);
    }
    CHECK(s.peaks()[i] == Catch::Approx(s.levels()[i]).margin(0.05));
}

TEST_CASE("spectrum: overlapping reads, gaps and a new rate", "[spectrum]")
{
    const std::vector<float> v = sine(440.0, 0.3, 20000);
    // Contiguous reads of 1000 frames.
    SpectrumAnalyzer a;
    for (std::size_t i = 0; i < v.size(); i += 1000) {
        a.feed(std::span<const float>(v).subspan(i, 1000), i + 1000, rate, 0.0);
    }
    // Every read the latest 8192 (the frames already fed are skipped).
    SpectrumAnalyzer b;
    for (std::size_t e = 1000; e <= v.size(); e += 1000) {
        const std::size_t n = std::min<std::size_t>(8192, e);
        b.feed(std::span<const float>(v).subspan(e - n, n), e, rate, 0.0);
    }
    CHECK(a.analyses() == 1 + (20000 - 4096) / 2048);
    CHECK(b.analyses() == a.analyses());
    CHECK(std::equal(a.latest().begin(), a.latest().end(), b.latest().begin()));
    CHECK(a.gaps() == 0);
    CHECK(b.gaps() == 0);
    CHECK(b.fed_end() == 20000);
    // The same read again: nothing new.
    CHECK(b.feed(std::span<const float>(v).last(8192), 20000, rate, 0.0) == 0);
    CHECK(b.analyses() == a.analyses());

    // A gap: frames 20000-21999 never read. The overlap restarts: no
    // analysis until 4096 new frames.
    const std::vector<float> w = sine(440.0, 0.3, 8000, rate, 22000);
    CHECK(b.feed(std::span<const float>(w).first(3000), 25000, rate, 0.0) == 0);
    CHECK(b.gaps() == 1);
    CHECK(b.feed(std::span<const float>(w).subspan(3000, 1096), 26096, rate, 0.0) == 1);
    CHECK(b.feed(std::span<const float>(w).subspan(4096, 2047), 28143, rate, 0.0) == 0);
    CHECK(b.feed(std::span<const float>(w).subspan(6143, 1), 28144, rate, 0.0) == 1);

    // A new rate (Engine::prepare): the overlap restarts, the bins move.
    const auto restarts = b.restarts();
    const std::vector<float> x = sine(440.0, 0.3, 4096, 96000.0);
    CHECK(b.feed(std::span<const float>(x).first(4095), 32239, 96000.0, 0.0) == 0);
    CHECK(b.restarts() == restarts + 1);
    CHECK(b.sample_rate() == 96000.0);
    CHECK(b.feed(std::span<const float>(x).last(1), 32240, 96000.0, 0.0) == 1);
    CHECK(b.latest()[argmax(b.latest())] == Catch::Approx(db(0.3)).margin(0.5));
    CHECK(std::fabs(b.point_hz(argmax(b.latest())) - 440.0) <= 96000.0 / 4096.0);

    // A tap gone or not started (no frames, rate 0): nothing.
    CHECK(b.feed({}, 0, 0.0, 0.0) == 0);
    CHECK(b.feed(std::span<const float>(x).first(16), 32256, 0.0, 0.0) == 0);
    CHECK(b.sample_rate() == 96000.0);

    // clear(): the floor, and the next read starts afresh.
    b.clear();
    CHECK(b.sample_rate() == 0.0);
    CHECK(b.levels()[argmax(b.levels())] == spectrum_floor_db);
}

TEST_CASE("spectrum: the readout: frequency, level, note and cents", "[spectrum]")
{
    using pun::ui::spectrum_readout;
    // ADR 0255's example, with the app's note names (C3 = 60): 1.2 kHz is
    // D5 +37 cents.
    auto r = spectrum_readout(pun::ui::spectrum_x(1200.0), -18.2f);
    CHECK(r.hz == Catch::Approx(1200.0));
    CHECK(r.note == 86);
    CHECK(r.cents == 37);
    CHECK(r.text == "1.2K HZ \xc2\xb7 -18 DB \xc2\xb7 D5 +37 CT");
    r = spectrum_readout(pun::ui::spectrum_x(440.0), -6.0f);
    CHECK(r.note == 69);
    CHECK(r.cents == 0);
    CHECK(r.text == "440 HZ \xc2\xb7 -6 DB \xc2\xb7 A3 +0 CT");
    r = spectrum_readout(pun::ui::spectrum_x(261.6255653), -90.0f); // note 60: C3 here
    CHECK(r.text == "262 HZ \xc2\xb7 -90 DB \xc2\xb7 C3 +0 CT");
    // The ends of the axis (clamped): 20 Hz is D#-1 +49, 20 kHz D#9 +8.
    r = spectrum_readout(-1.0, -40.0f);
    CHECK(r.hz == Catch::Approx(20.0));
    CHECK(r.text == "20 HZ \xc2\xb7 -40 DB \xc2\xb7 D#-1 +49 CT");
    r = spectrum_readout(2.0, 2.6f);
    CHECK(r.note == 135);
    CHECK(r.text == "20.0K HZ \xc2\xb7 +3 DB \xc2\xb7 D#9 +8 CT");
    // A little below a note: minus cents.
    r = spectrum_readout(pun::ui::spectrum_x(435.0), 0.0f);
    CHECK(r.note == 69);
    CHECK(r.cents == -20);
    CHECK(r.text == "435 HZ \xc2\xb7 0 DB \xc2\xb7 A3 -20 CT");

    CHECK(pun::ui::spectrum_hz_text(62.4) == "62 HZ");
    CHECK(pun::ui::spectrum_hz_text(999.4) == "999 HZ");
    CHECK(pun::ui::spectrum_hz_text(999.6) == "1.0K HZ");
    CHECK(pun::ui::spectrum_hz_text(12500.0) == "12.5K HZ");
    CHECK(pun::ui::spectrum_db_text(-0.4f) == "0 DB");
    CHECK(pun::ui::spectrum_db_text(-17.6f) == "-18 DB");
    CHECK(pun::ui::spectrum_note_text(61, -3) == "C#3 -3 CT");

    // The note names: unclamped for the readout, clamped as before elsewhere.
    CHECK(pun::ui::note_name_unclamped(135) == "D#9");
    CHECK(pun::ui::note_name_unclamped(60) == "C3");
    CHECK(pun::ui::note_name_unclamped(0) == "C-2");
    CHECK(pun::ui::note_name_unclamped(-1) == "B-3");
    CHECK(pun::ui::note_name(135) == "G8");
    CHECK(pun::ui::note_name(-5) == "C-2");

    // From an analyzer: its level at x.
    SpectrumAnalyzer a;
    std::uint64_t end = 0;
    feed(a, sine(1000.0, 0.125, 4096), end);
    r = spectrum_readout(a, pun::ui::spectrum_x(1000.0));
    CHECK(r.db == a.level_at(pun::ui::spectrum_x(1000.0)));
    CHECK(r.text == "1.0K HZ \xc2\xb7 -18 DB \xc2\xb7 B4 +21 CT");
}

TEST_CASE("spectrum taps: shared, at most 8, moved and dropped", "[spectrum]")
{
    FakeSource source;
    {
        SpectrumTaps taps(source);
        REQUIRE(taps.want(AnalysisPoint::main));
        CHECK(taps.want(AnalysisPoint::main, 5)); // MAIN has no track: the same point
        CHECK(taps.wants(AnalysisPoint::main) == 2);
        CHECK(taps.points_wanted() == 1);
        CHECK(taps.taps_held() == 1);
        CHECK(source.taps.size() == 1);
        const SpectrumAnalyzer* main = taps.find(AnalysisPoint::main);
        REQUIRE(main != nullptr);
        taps.unwant(AnalysisPoint::main);
        CHECK(taps.find(AnalysisPoint::main) == main); // still one want
        taps.unwant(AnalysisPoint::main);
        CHECK(taps.find(AnalysisPoint::main) == nullptr);
        CHECK(source.drops == 1);
        CHECK(source.live() == 0);
        taps.unwant(AnalysisPoint::main); // not wanted: nothing
        CHECK(source.drops == 1);

        // PRE and POST of one track are two points; 8 at most.
        REQUIRE(taps.want(AnalysisPoint::main));
        for (std::size_t t = 0; t < 7; ++t) {
            REQUIRE(taps.want(AnalysisPoint::track_post, t));
        }
        CHECK(taps.points_wanted() == 8);
        CHECK_FALSE(taps.want(AnalysisPoint::track_pre, 0));
        CHECK(taps.find(AnalysisPoint::track_pre, 0) == nullptr);
        CHECK(taps.want(AnalysisPoint::track_post, 3)); // shared: still fine
        CHECK(taps.wants(AnalysisPoint::track_post, 3) == 2);
        CHECK(source.live() == 8);

        // A tap moved (the selected track changed): dropped, another added.
        taps.unwant(AnalysisPoint::track_post, 6);
        CHECK(taps.want(AnalysisPoint::track_pre, 6));
        CHECK(source.live() == 8);
        CHECK(source.taps.size() == 10);
        CHECK(source.taps.back().point == AnalysisPoint::track_pre);
        CHECK(source.taps.back().track == 6);
    }
    // The taps go with it.
    CHECK(source.live() == 0);
    CHECK(source.drops == 10);
}

TEST_CASE("spectrum taps: polled about 30 times a second, read and analysed", "[spectrum]")
{
    FakeSource source;
    SpectrumTaps taps(source);
    REQUIRE(taps.want(AnalysisPoint::main));
    REQUIRE(taps.want(AnalysisPoint::track_post, 2));
    // A 60 Hz frame clock for 2 s, 800 frames a frame at 48 kHz.
    bool changed = false;
    for (int frame = 0; frame <= 120; ++frame) {
        source.run(800);
        changed |= taps.poll(frame * 1000.0 / 60.0);
    }
    CHECK(changed);
    CHECK(taps.polls() == 61); // every other frame
    const SpectrumAnalyzer* a = taps.find(AnalysisPoint::track_post, 2);
    REQUIRE(a != nullptr);
    CHECK(a->sample_rate() == rate);
    CHECK(a->gaps() == 0);
    CHECK(a->analyses() == 1 + (121 * 800 - 4096) / 2048);
    CHECK(taps.analyses() == 2 * a->analyses());
    const std::size_t i = argmax(a->levels());
    CHECK(std::fabs(a->point_hz(i) - 1000.0) <= bin_hz);
    CHECK(a->levels()[i] == Catch::Approx(db(0.5)).margin(0.5));

    // A 144 Hz clock: still about 30 a second.
    SpectrumTaps fast(source);
    for (int frame = 0; frame < 144; ++frame) {
        fast.poll(frame * 1000.0 / 144.0);
    }
    CHECK(fast.polls() >= 28);
    CHECK(fast.polls() <= 31);

    // A poll that comes late (a stall of 300 ms): a gap, and an analysis
    // at once from the latest 8192 frames.
    const auto before = a->analyses();
    source.run(14400);
    taps.poll(2400.0);
    CHECK(a->gaps() == 1);
    CHECK(a->analyses() == before + 1 + (8192 - 4096) / 2048);
}

TEST_CASE("spectrum taps: an add the engine refused is tried again", "[spectrum]")
{
    FakeSource source;
    SpectrumTaps taps(source);
    source.refuse = true; // a full command queue
    REQUIRE(taps.want(AnalysisPoint::track_pre, 1));
    CHECK(taps.points_wanted() == 1);
    CHECK(taps.taps_held() == 0);
    REQUIRE(taps.find(AnalysisPoint::track_pre, 1) != nullptr); // drawn at the floor meanwhile
    taps.poll(0.0);
    CHECK(taps.taps_held() == 0);
    source.refuse = false;
    taps.poll(10.0); // not due
    CHECK(taps.taps_held() == 0);
    taps.poll(40.0);
    CHECK(taps.taps_held() == 1);
    CHECK(source.taps.size() == 1);
    taps.clear();
    CHECK(taps.points_wanted() == 0);
    CHECK(source.live() == 0);
}

TEST_CASE("spectrum taps: through the view model, over the engine", "[spectrum]")
{
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });
    REQUIRE(model.spectrum().want(AnalysisPoint::main));
    REQUIRE(model.spectrum().want(AnalysisPoint::track_post, 0));
    CHECK(engine.analysis_taps_active() == 2);

    std::array<float, 512> left{};
    std::array<float, 512> right{};
    float* outputs[] = {left.data(), right.data()};
    std::uint32_t dirty = 0;
    for (int frame = 0; frame < 30; ++frame) {
        for (int b = 0; b < 3; ++b) { // 32 ms of audio a frame
            engine.render(outputs, 2, 512);
        }
        dirty |= model.update(frame * 1000.0 / 30.0);
    }
    const SpectrumAnalyzer* a = model.spectrum().find(AnalysisPoint::main);
    REQUIRE(a != nullptr);
    CHECK(a->sample_rate() == 48000.0);
    CHECK(a->analyses() > 10);
    CHECK(a->gaps() == 0);
    // A silent engine: the floor, and nothing to redraw.
    CHECK(a->levels()[argmax(a->levels())] == spectrum_floor_db);
    CHECK((dirty & pun::ui::dirty_spectrum) == 0);

    model.spectrum().unwant(AnalysisPoint::main);
    CHECK(engine.analysis_taps_active() == 1);
    model.spectrum().clear();
    CHECK(engine.analysis_taps_active() == 0);
}

TEST_CASE("spectrum: the cost of an analysis", "[spectrum][slow]")
{
    // One analysis: the window, the FFT of 4096, the smoothing onto 512
    // points; and a poll of 7 taps (0255's most) with fresh frames.
    const std::vector<float> v = pink(48000 * 20);
    SpectrumAnalyzer a;
    std::uint64_t end = 0;
    const auto t0 = std::chrono::steady_clock::now();
    const std::size_t ran = feed(a, v, end);
    const auto t1 = std::chrono::steady_clock::now();
    const double us = std::chrono::duration<double, std::micro>(t1 - t0).count() / static_cast<double>(ran);
    WARN("one analysis: " << us << " us (" << ran << " analyses)");
    CHECK(us < 2000.0);

    // A poll: the engine's 7 rings read (8192 frames each) and analysed.
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::EngineAnalysisTaps source(engine);
    SpectrumTaps taps(source);
    for (std::size_t t = 0; t < 7; ++t) {
        REQUIRE(taps.want(AnalysisPoint::track_post, t));
    }
    std::array<float, 512> left{};
    std::array<float, 512> right{};
    float* outputs[] = {left.data(), right.data()};
    double total_us = 0.0;
    double worst_us = 0.0;
    double first_us = 0.0;
    constexpr int polls = 300;
    for (int k = 0; k < polls; ++k) {
        for (int b = 0; b < 3; ++b) { // 32 ms at 48 kHz
            engine.render(outputs, 2, 512);
        }
        const auto p0 = std::chrono::steady_clock::now();
        taps.poll(k * 1000.0 / 30.0);
        const double t = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - p0).count();
        total_us += t;
        if (k == 0) {
            first_us = t; // the kernels built for the rate
        } else {
            worst_us = std::max(worst_us, t);
        }
    }
    CHECK(taps.polls() == polls);
    WARN("a poll of 7 taps: " << total_us / polls << " us mean, " << worst_us << " us worst after the first ("
                              << first_us << " us), " << taps.analyses() << " analyses in " << polls << " polls");
    CHECK(total_us / polls < 5000.0);
}
