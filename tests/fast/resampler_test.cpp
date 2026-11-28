// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Windowed-sinc resampler (issue #10): alias and image rejection, passband
// flatness, pitch, and the voice path under the audio-thread guard. The
// linear resampler is measured alongside for comparison.
//
// Method: tones are chosen so that what the test looks for (the tone, or its
// alias) has a whole number of periods in the analysed 8192 output frames,
// so a rectangular-window FFT shows it in one bin with no leakage. Levels are
// dB relative to the input tone's amplitude (1.0). "Passband": up to
// 0.9 x the Nyquist frequency of the slower of the two rates.

#include "support/offline_render.hpp"
#include "support/realtime_stress.hpp"
#include "support/signal_analysis.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/project_snapshot.hpp>
#include <pun/engine/resampler.hpp>
#include <pun/engine/sample.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <span>
#include <stdexcept>
#include <vector>

using pun::engine::Command;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::LinearResampler;
using pun::engine::ResamplerKind;
using pun::engine::Sample;
using pun::engine::SincResampler;
using pun::engine::SincTable;
using pun::test::AudioBuffer;
using pun::test::OfflineRenderOptions;
using pun::test::ViolationLog;

namespace {

constexpr std::size_t fft_size = 8192;
constexpr std::size_t margin = 256; // output frames skipped before the analysed ones
constexpr double pi = 3.14159265358979323846;

const SincTable& table()
{
    static const SincTable t; // test code: one table for the whole file
    return t;
}

double db(double amplitude)
{
    return 20.0 * std::log10(std::max(amplitude, 1e-300));
}

std::vector<float> tone(double frequency, double rate, std::size_t frames)
{
    std::vector<float> v(frames);
    for (std::size_t i = 0; i < frames; ++i) {
        v[i] = static_cast<float>(std::sin(2.0 * pi * frequency * static_cast<double>(i) / rate));
    }
    return v;
}

// Input frames for margin + fft_size + margin output frames.
std::size_t input_frames(double step)
{
    return static_cast<std::size_t>(std::ceil(static_cast<double>(fft_size + 2 * margin) * step)) + 1;
}

// The linear resampler at the same positions resample() reads.
std::vector<float> resample_linear(std::span<const float> input, double step)
{
    const auto s = Sample::make_mono(1.0, input);
    const LinearResampler r;
    std::vector<float> out;
    for (std::size_t n = 0; static_cast<double>(n) * step < static_cast<double>(input.size()); ++n) {
        out.push_back(r.read(s->channel(0), static_cast<double>(n) * step, step));
    }
    return out;
}

std::vector<double> spectrum(std::span<const float> out)
{
    REQUIRE(out.size() >= margin + fft_size);
    return pun::test::amplitude_spectrum(out.subspan(margin, fft_size));
}

// The strongest bin in [0, last], skipping `except`.
double strongest(const std::vector<double>& s, std::size_t last, std::size_t except = SIZE_MAX)
{
    double m = 0.0;
    for (std::size_t b = 0; b <= last; ++b) {
        if (b != except) {
            m = std::max(m, s[b]);
        }
    }
    return m;
}

std::size_t passband_bins()
{
    return static_cast<std::size_t>(0.9 * static_cast<double>(fft_size / 2));
}

} // namespace

TEST_CASE("sinc resampler reads integer positions exactly; resample() at step 1 is the input", "[resampler]")
{
    std::vector<float> v(300);
    for (std::size_t i = 0; i < v.size(); ++i) {
        v[i] = std::sin(0.37f * static_cast<float>(i)) + 0.1f;
    }
    const auto s = Sample::make_mono(48000.0, v);
    const SincResampler r(table());
    for (std::int64_t i = -1; i <= 300; ++i) {
        const float expected = i >= 0 && i < 300 ? v[static_cast<std::size_t>(i)] : 0.0f;
        CHECK(r.read(s->channel(0), static_cast<double>(i), 1.0) == expected);
        CHECK(r.read(s->channel(0), static_cast<double>(i), -0.5) == expected);
    }
    CHECK(pun::engine::resample(v, 1.0, table()) == v);

    // Length: every n with n x step < frames.
    CHECK(pun::engine::resample(v, 2.0, table()).size() == 150);
    CHECK(pun::engine::resample(v, 3.0, table()).size() == 100);
    CHECK(pun::engine::resample(v, 44100.0 / 48000.0, table()).size() == 327); // ceil(300 x 48 / 44.1)
    CHECK(pun::engine::resample({}, 1.5, table()).empty());
    CHECK_THROWS_AS(pun::engine::resample(v, 0.0, table()), std::invalid_argument);
    CHECK_THROWS_AS(pun::engine::resample(v, -1.0, table()), std::invalid_argument);

    // DC stays DC away from the edges, at any speed.
    const std::vector<float> dc(4000, 0.5f);
    for (const double step : {0.3, 0.91875, 1.0884, 1.5, 2.0, 5.0}) {
        const std::vector<float> out = pun::engine::resample(dc, step, table());
        const auto mid = static_cast<std::size_t>(std::ceil(200.0 / std::min(step, 1.0)));
        for (std::size_t n = mid; n + mid < out.size(); ++n) {
            INFO("step " << step << " n " << n);
            REQUIRE(std::fabs(out[n] - 0.5f) < 2e-5f);
        }
    }
}

TEST_CASE("sinc resampler keeps aliases under -90 dB in the passband when reading faster", "[resampler][quality]")
{
    // A tone above the output's Nyquist frequency (1.1 x up to 0.98 x the
    // input's), read 1.5x / 2x / 3x faster: whatever lands in the passband
    // is alias. Steps above 2 are offline only (resample()); a voice clamps
    // at 2 (SincResampler::max_scale).
    constexpr double in_rate = 48000.0;
    const std::size_t pass = passband_bins();
    for (const double step : {1.5, 2.0, 3.0}) {
        const double out_rate = in_rate / step;
        double worst_sinc = 0.0;
        double worst_linear = 0.0;
        int tones = 0;
        for (int m = 1; m <= 3; ++m) {
            for (const int sign : {-1, 1}) {
                for (const std::size_t b : {1u, 500u, 1000u, 1500u, 2000u, 2500u, 3000u, 3400u, 3686u}) {
                    const double f = m * out_rate + sign * static_cast<double>(b) * out_rate / fft_size;
                    if (f < 0.55 * out_rate || f > 0.49 * in_rate) {
                        continue;
                    }
                    const std::vector<float> in = tone(f, in_rate, input_frames(step));
                    worst_sinc = std::max(worst_sinc, strongest(spectrum(pun::engine::resample(in, step, table())), pass));
                    worst_linear = std::max(worst_linear, strongest(spectrum(resample_linear(in, step)), pass));
                    ++tones;
                }
            }
        }
        std::printf("resampler alias, step %.2f (%d tones %.0f-%.0f Hz at 48 kHz): sinc %.1f dB, linear %.1f dB\n",
                    step, tones, 0.55 * out_rate, 0.49 * in_rate, db(worst_sinc), db(worst_linear));
        INFO("step " << step << ": sinc " << db(worst_sinc) << " dB, linear " << db(worst_linear) << " dB");
        CHECK(tones >= 3);
        CHECK(db(worst_sinc) < -90.0);
        CHECK(db(worst_linear) > -60.0); // the measurement does see aliasing
    }
}

TEST_CASE("sinc resampler passband is flat to 0.9 x Nyquist, with images and spurs under -90 dB", "[resampler][quality]")
{
    struct Conversion {
        double in_rate;
        double out_rate;
    };
    const Conversion conversions[] = {{44100.0, 48000.0}, {48000.0, 44100.0}, {48000.0, 32000.0}, {44100.0, 96000.0}};
    const std::size_t pass = passband_bins();
    for (const Conversion& c : conversions) {
        const double step = c.in_rate / c.out_rate;
        const double nyquist = 0.5 * std::min(c.in_rate, c.out_rate);
        const auto edge = static_cast<std::size_t>(0.9 * nyquist * fft_size / c.out_rate);
        double sinc_dev = 0.0;  // largest |gain| in dB
        double sinc_spur = 0.0; // strongest other bin in the passband
        double linear_low = 0.0;
        double linear_spur = 0.0;
        for (const std::size_t b : {std::size_t{1}, std::size_t{200}, std::size_t{1000}, std::size_t{2000},
                                    std::size_t{3000}, edge}) {
            if (b > edge) {
                continue;
            }
            const double f = static_cast<double>(b) * c.out_rate / fft_size;
            const std::vector<float> in = tone(f, c.in_rate, input_frames(step));
            const std::size_t spur_last = std::min(pass, static_cast<std::size_t>(0.9 * nyquist * fft_size / c.out_rate));
            const auto s = spectrum(pun::engine::resample(in, step, table()));
            sinc_dev = std::max(sinc_dev, std::fabs(db(s[b])));
            sinc_spur = std::max(sinc_spur, strongest(s, spur_last, b));
            const auto l = spectrum(resample_linear(in, step));
            linear_low = std::min(linear_low, db(l[b]));
            linear_spur = std::max(linear_spur, strongest(l, spur_last, b));
        }
        std::printf("resampler passband, %.1f -> %.1f kHz, tones to %.0f Hz: sinc gain within +-%.5f dB, spurs %.1f dB; "
                    "linear gain down to %.2f dB, spurs %.1f dB\n",
                    c.in_rate / 1000.0, c.out_rate / 1000.0, 0.9 * nyquist, sinc_dev, db(sinc_spur), linear_low,
                    db(linear_spur));
        INFO(c.in_rate << " -> " << c.out_rate << ": sinc +-" << sinc_dev << " dB, spurs " << db(sinc_spur) << " dB");
        CHECK(sinc_dev < 0.01);
        CHECK(db(sinc_spur) < -90.0);
        CHECK(linear_low < -1.0); // linear droops towards Nyquist
    }
}

namespace {

AudioBuffer play_root(Engine& engine, std::shared_ptr<const Sample> sample, ResamplerKind kind, std::int64_t frames)
{
    auto snapshot = pun::test::sampler_snapshot(std::move(sample), 60, pun::test::instant_envelope());
    snapshot->zone.resampler = kind;
    engine.publish(std::move(snapshot));
    OfflineRenderOptions options;
    options.channels = 1;
    options.script = {{0, Command::make_note_on(60, 1.0f)}};
    return pun::test::render_offline(engine, frames, options);
}

} // namespace

TEST_CASE("a 44.1 kHz sample through the sinc resampler in a 48 kHz engine is in tune within 1 cent",
          "[resampler][pitch]")
{
    CHECK(pun::engine::SamplerZone{}.resampler == ResamplerKind::sinc); // the default
    for (const double f : {440.0, 5000.0, 15000.0}) {
        Engine engine(pun::test::manual_pitch_cache({}, 0));
        engine.prepare(48000.0, 128);
        const AudioBuffer out = play_root(engine, pun::test::sine_sample(f, 44100.0, 3.0, 0.8), ResamplerKind::sinc, 100000);
        const double measured =
            pun::test::estimate_frequency(std::span<const float>(out.channels[0]).subspan(4800, 90000), 48000.0);
        const double cents = pun::test::cents_between(measured, f);
        std::printf("resampler pitch, 44.1 -> 48 kHz, %.0f Hz: %.5f cents\n", f, cents);
        INFO(f << " Hz: " << cents << " cents");
        CHECK(std::fabs(cents) < 1.0);
        CHECK(engine.voices().info(0).rate == 44100.0 / 48000.0);
    }
}

TEST_CASE("at the engine's rate the sinc voice is bit-identical to the linear one", "[resampler]")
{
    const auto sample = pun::test::sine_sample(440.0, 48000.0, 0.5, 0.8);
    AudioBuffer out[2];
    for (const ResamplerKind kind : {ResamplerKind::linear, ResamplerKind::sinc}) {
        Engine engine(pun::test::manual_pitch_cache({}, 0));
        engine.prepare(48000.0, 128);
        out[kind == ResamplerKind::sinc ? 1 : 0] = play_root(engine, sample, kind, 30000);
    }
    CHECK(out[0].channels[0] == out[1].channels[0]);
    CHECK(pun::test::peak(out[1].channels[0]) > 0.7);
}

TEST_CASE("a 96 kHz sample in a 48 kHz engine: the sinc voice rejects aliases, under the audio-thread guard",
          "[resampler][quality][realtime][rt-guard]")
{
    // Rate 2: the voice widens the kernel to its limit (max_scale).
    ViolationLog log;
    const std::size_t pass = passband_bins();
    const std::int64_t frames = static_cast<std::int64_t>(margin + fft_size + margin);
    double alias[2] = {0.0, 0.0}; // linear, sinc
    double gain_dev = 0.0;
    for (const ResamplerKind kind : {ResamplerKind::linear, ResamplerKind::sinc}) {
        const int k = kind == ResamplerKind::sinc ? 1 : 0;
        EngineConfig config = pun::test::manual_pitch_cache({}, 0);
        config.violation_handler = &ViolationLog::record;
        config.violation_context = &log;
        // Aliases: tones between 1.1 x and 2 x the output's Nyquist frequency.
        for (const std::size_t b : {1u, 1000u, 2500u, 3686u}) {
            const double f = 48000.0 - static_cast<double>(b) * 48000.0 / fft_size;
            Engine engine(config);
            engine.set_master_limit_on(false); // timing / bit-exact MAIN: no limiter delay (issue #51)
            engine.prepare(48000.0, 128);
            const auto sample = Sample::make_mono(96000.0, tone(f, 96000.0, static_cast<std::size_t>(2 * frames + 200)));
            const AudioBuffer out = play_root(engine, sample, kind, frames);
            alias[k] = std::max(alias[k], strongest(spectrum(out.channels[0]), pass));
            CHECK(engine.voices().info(0).rate == 2.0);
        }
        if (kind == ResamplerKind::sinc) {
            for (const std::size_t b : {500u, 2000u, 3686u}) {
                const double f = static_cast<double>(b) * 48000.0 / fft_size;
                Engine engine(config);
                engine.set_master_limit_on(false); // timing / bit-exact MAIN: no limiter delay (issue #51)
                engine.prepare(48000.0, 128);
                const auto sample = Sample::make_mono(96000.0, tone(f, 96000.0, static_cast<std::size_t>(2 * frames + 200)));
                const AudioBuffer out = play_root(engine, sample, kind, frames);
                gain_dev = std::max(gain_dev, std::fabs(db(spectrum(out.channels[0])[b])));
            }
        }
    }
    std::printf("resampler voice, 96 -> 48 kHz: alias sinc %.1f dB, linear %.1f dB; sinc passband within +-%.5f dB\n",
                db(alias[1]), db(alias[0]), gain_dev);
    CHECK(db(alias[1]) < -90.0);
    CHECK(db(alias[0]) > -60.0);
    CHECK(gain_dev < 0.01);
    CHECK(log.total() == 0);
}
