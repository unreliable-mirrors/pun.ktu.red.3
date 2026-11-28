// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// EXPORT (issue #159, ADR 0182): the export's sample-rate conversion.
// Lengths, streaming in any block sizes, a sine's level and frequency kept
// in the passband, nothing above the output's Nyquist folding back, and the
// images of an upsampling removed. Platform test.

#include <pun/platform/export_resampler.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <numbers>
#include <utility>
#include <vector>

using pun::platform::ExportResampler;

namespace {

std::vector<float> sine(double hz, double rate, std::size_t frames, double amp)
{
    std::vector<float> out(frames);
    for (std::size_t i = 0; i < frames; ++i) {
        out[i] = static_cast<float>(amp * std::sin(2.0 * std::numbers::pi * hz * static_cast<double>(i) / rate));
    }
    return out;
}

// Converts a mono signal in one go.
std::vector<float> convert(const std::vector<float>& in, double from, double to)
{
    ExportResampler r(from, to, 1);
    std::vector<std::vector<float>> out(1);
    const float* p[1] = {in.data()};
    r.push(p, in.size(), out);
    r.finish(out);
    return out[0];
}

struct Fit {
    double amp = 0.0;      // the fitted sine's amplitude
    double residual = 0.0; // RMS of what's left, relative to the fitted sine's RMS
};

// Least-squares fit of a sine at `hz` over [from, from + n).
Fit fit_sine(const std::vector<float>& x, double hz, double rate, std::size_t from, std::size_t n)
{
    double ss = 0, cc = 0, sc = 0, ys = 0, yc = 0;
    for (std::size_t i = from; i < from + n; ++i) {
        const double w = 2.0 * std::numbers::pi * hz * static_cast<double>(i) / rate;
        const double s = std::sin(w), c = std::cos(w);
        ss += s * s;
        cc += c * c;
        sc += s * c;
        ys += x[i] * s;
        yc += x[i] * c;
    }
    const double det = ss * cc - sc * sc;
    const double a = (ys * cc - yc * sc) / det;
    const double b = (yc * ss - ys * sc) / det;
    double err = 0.0;
    for (std::size_t i = from; i < from + n; ++i) {
        const double w = 2.0 * std::numbers::pi * hz * static_cast<double>(i) / rate;
        const double e = x[i] - (a * std::sin(w) + b * std::cos(w));
        err += e * e;
    }
    Fit f;
    f.amp = std::sqrt(a * a + b * b);
    f.residual = std::sqrt(err / static_cast<double>(n)) / (f.amp / std::sqrt(2.0));
    return f;
}

double rms(const std::vector<float>& x, std::size_t from, std::size_t n)
{
    double s = 0.0;
    for (std::size_t i = from; i < from + n; ++i) {
        s += static_cast<double>(x[i]) * x[i];
    }
    return std::sqrt(s / static_cast<double>(n));
}

double db(double x) { return 20.0 * std::log10(x); }

} // namespace

TEST_CASE("export resampler gives the input's length at the new rate", "[export]")
{
    CHECK(ExportResampler::output_frames(48000, 48000, 44100) == 44100);
    CHECK(ExportResampler::output_frames(44100, 44100, 96000) == 96000);
    CHECK(ExportResampler::output_frames(1, 48000, 44100) == 1);
    CHECK(ExportResampler::output_frames(1001, 48000, 44100) == 920); // ceil(1001 * 147 / 160)
    CHECK(ExportResampler::output_frames(0, 48000, 44100) == 0);

    for (const auto& [from, to] : {std::pair{48000.0, 44100.0}, std::pair{44100.0, 48000.0},
                                   std::pair{96000.0, 44100.0}, std::pair{44100.0, 96000.0},
                                   std::pair{48000.0, 96000.0}, std::pair{96000.0, 48000.0}}) {
        const auto in = sine(440.0, from, 12345, 0.5);
        CHECK(static_cast<std::int64_t>(convert(in, from, to).size()) ==
              ExportResampler::output_frames(12345, from, to));
    }
}

TEST_CASE("export resampler streams in any block sizes with the same result", "[export]")
{
    const auto in = sine(1234.5, 48000, 20000, 0.7);
    const auto whole = convert(in, 48000, 44100);

    ExportResampler r(48000, 44100, 1);
    std::vector<std::vector<float>> out(1);
    std::size_t at = 0;
    std::size_t step = 1;
    while (at < in.size()) {
        const std::size_t n = std::min(step, in.size() - at);
        const float* p[1] = {in.data() + at};
        r.push(p, n, out);
        at += n;
        step = step * 7 % 997 + 1; // 1, 8, 57, 400, ...: odd sizes
    }
    r.finish(out);
    REQUIRE(out[0].size() == whole.size());
    CHECK(out[0] == whole);
}

TEST_CASE("export resampler keeps a sine's level and frequency", "[export]")
{
    // 1 kHz and 19 kHz (inside the 0.45 x 44.1 kHz passband), 48 -> 44.1 kHz:
    // one second, fitted over the middle half.
    for (const double hz : {1000.0, 19000.0}) {
        const auto out = convert(sine(hz, 48000, 48000, 0.5), 48000, 44100);
        const Fit f = fit_sine(out, hz, 44100, 11025, 22050);
        INFO(hz << " Hz: level error " << db(f.amp / 0.5) << " dB, residual " << db(f.residual) << " dB");
        CHECK(std::abs(db(f.amp / 0.5)) < 0.01);
        CHECK(db(f.residual) < -100.0); // anything else (a wrong frequency, distortion) shows here
    }
    // Up: 44.1 -> 96 kHz.
    const auto up = convert(sine(1000.0, 44100, 44100, 0.5), 44100, 96000);
    const Fit f = fit_sine(up, 1000.0, 96000, 24000, 48000);
    CHECK(std::abs(db(f.amp / 0.5)) < 0.01);
    CHECK(db(f.residual) < -100.0);
}

TEST_CASE("export resampler lets nothing above the new Nyquist fold back", "[export]")
{
    // 96 -> 44.1 kHz: 23 kHz and 30 kHz are above 22.05 kHz; they'd alias to
    // 21.1 and 14.1 kHz. What comes out must be the stopband's floor.
    for (const double hz : {23000.0, 30000.0, 40000.0}) {
        const auto out = convert(sine(hz, 96000, 96000, 0.5), 96000, 44100);
        const double level = db(rms(out, 11025, 22050) / (0.5 / std::sqrt(2.0)));
        INFO(hz << " Hz: " << level << " dB");
        CHECK(level < -110.0);
    }
    // 48 -> 44.1 kHz, 23 kHz.
    const auto out = convert(sine(23000.0, 48000, 48000, 0.5), 48000, 44100);
    CHECK(db(rms(out, 11025, 22050) / (0.5 / std::sqrt(2.0))) < -110.0);
}

TEST_CASE("export resampler removes an upsampling's images", "[export]")
{
    // 44.1 -> 96 kHz, 15 kHz: its image at 29.1 kHz must be gone.
    const auto out = convert(sine(15000.0, 44100, 44100, 0.5), 44100, 96000);
    const Fit f = fit_sine(out, 15000.0, 96000, 24000, 48000);
    INFO("residual " << db(f.residual) << " dB");
    CHECK(std::abs(db(f.amp / 0.5)) < 0.01);
    CHECK(db(f.residual) < -100.0);
}

TEST_CASE("export resampler keeps the channels apart", "[export]")
{
    const auto l = sine(1000.0, 48000, 9600, 0.5);
    const std::vector<float> r(9600, 0.0f);
    ExportResampler rs(48000, 44100, 2);
    std::vector<std::vector<float>> out(2);
    const float* p[2] = {l.data(), r.data()};
    rs.push(p, l.size(), out);
    rs.finish(out);
    REQUIRE(out[0].size() == out[1].size());
    CHECK(out[0] == convert(l, 48000, 44100));
    for (const float v : out[1]) {
        REQUIRE(v == 0.0f);
    }
}
