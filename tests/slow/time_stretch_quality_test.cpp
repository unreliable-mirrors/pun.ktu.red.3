// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The time-stretcher's quality sweep (issue #187, ADR 0209): every method
// on tones, chords, a bass, a drum loop (dry and over a pad) and a stereo
// mix, at ratios 0.25x to 4x, with the measurements printed as a table.
// It checks only loose bounds; the fast suite holds the real gates. With
// PUN_STRETCH_WAV_DIR set, it also writes every render there as a WAV.

#include "support/audio_buffer.hpp"
#include "support/signal_analysis.hpp"
#include "support/stretch_analysis.hpp"
#include "support/wav_file.hpp"

#include <pun/engine/sample.hpp>
#include <pun/engine/time_stretch.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

using pun::engine::Sample;
using pun::engine::StretchMethod;
using pun::engine::StretchSettings;
using pun::engine::TimeMap;
using pun::engine::render_time_stretched;

namespace {

constexpr double rate = 48000.0;

struct Method {
    const char* name;
    StretchSettings settings;
};

std::vector<Method> methods()
{
    std::vector<Method> list;
    StretchSettings pv;
    list.push_back({"pv", pv});
    StretchSettings pv_plain = pv;
    pv_plain.keep_transients = false;
    list.push_back({"pv-notr", pv_plain});
    StretchSettings pv_ov4 = pv;
    pv_ov4.overlap = 4;
    list.push_back({"pv-ov4", pv_ov4});
    StretchSettings pv_short = pv;
    pv_short.window_frames_48k = 2048;
    list.push_back({"pv-2048", pv_short});
    StretchSettings ws;
    ws.method = StretchMethod::wsola;
    list.push_back({"wsola", ws});
    StretchSettings ws_plain = ws;
    ws_plain.keep_transients = false;
    list.push_back({"wsola-notr", ws_plain});
    return list;
}

const double ratios[] = {0.25, 0.5, 0.75, 1.0, 1.25, 1.5, 2.0, 3.0, 4.0};

std::string wav_dir()
{
#ifdef _MSC_VER
    char* value = nullptr;
    std::size_t size = 0;
    if (_dupenv_s(&value, &size, "PUN_STRETCH_WAV_DIR") != 0 || value == nullptr) {
        return {};
    }
    std::string s(value);
    std::free(value);
    return s;
#else
    const char* value = std::getenv("PUN_STRETCH_WAV_DIR");
    return value != nullptr ? std::string(value) : std::string();
#endif
}

void save(const std::string& name, const Sample& s)
{
    const std::string dir = wav_dir();
    if (dir.empty()) {
        return;
    }
    pun::test::AudioBuffer buffer(s.sample_rate(), s.channel_count(), static_cast<std::size_t>(s.frames()));
    for (std::uint32_t c = 0; c < s.channel_count(); ++c) {
        std::copy_n(s.channel(c), s.frames(), buffer.channels[c].begin());
    }
    std::filesystem::create_directories(dir);
    pun::test::write_wav(std::filesystem::path(dir) / (name + ".wav"), buffer);
}

struct Timed {
    std::shared_ptr<const Sample> out;
    double seconds = 0.0;
};

Timed stretch(const Sample& source, double ratio, const StretchSettings& settings)
{
    const auto start = std::chrono::steady_clock::now();
    auto out = render_time_stretched(source, TimeMap::uniform(source.frames(), ratio), settings);
    const auto end = std::chrono::steady_clock::now();
    return {out, std::chrono::duration<double>(end - start).count()};
}

std::string ratio_name(double r)
{
    char text[16];
    std::snprintf(text, sizeof text, "%.2f", r);
    return text;
}

} // namespace

TEST_CASE("time stretch quality sweep: tones and chords", "[stretch][slow]")
{
    struct Tone {
        const char* name;
        std::vector<double> frequencies;
    };
    const std::vector<Tone> material = {
        {"sine440", {440.0}},
        {"chord", {261.6255653005986, 329.6275569128699, 391.99543598174927, 523.2511306011972, 659.2551138257398}},
        {"bass55", {55.0, 110.0, 165.0, 220.0}},
        {"high", {2793.825851464031, 4186.009044809578}},
    };
    std::printf("\nTONES: residual dB (lower: cleaner), warble dB (partial level std), worst cents, real-time x\n");
    std::printf("%-10s %-11s", "material", "method");
    for (double r : ratios) {
        std::printf(" | %-21s", ratio_name(r).c_str());
    }
    std::printf("\n");
    for (const Tone& tone : material) {
        const auto audio = pun::test::tones(tone.frequencies, rate, static_cast<std::size_t>(2.0 * rate));
        const auto source = Sample::make_mono(rate, audio);
        save(std::string(tone.name) + "-source", *source);
        for (const Method& m : methods()) {
            std::printf("%-10s %-11s", tone.name, m.name);
            for (double r : ratios) {
                const Timed t = stretch(*source, r, m.settings);
                REQUIRE(t.out);
                REQUIRE(t.out->frames() == TimeMap::uniform(source->frames(), r).output_frames());
                const auto score = pun::test::score_tones(pun::test::channel_span(*t.out, 0), tone.frequencies, rate);
                const double rtf = static_cast<double>(t.out->frames()) / rate / std::max(t.seconds, 1e-9);
                std::printf(" | %6.1f %5.2f %4.1f %4.0fx", score.residual_db, score.warble_db, score.worst_cents, rtf);
                save(std::string(tone.name) + "-" + m.name + "-x" + ratio_name(r), *t.out);
                if (std::string(m.name) == "pv") {
                    CHECK(score.worst_cents < 1.0);
                    CHECK(score.residual_db < -35.0);
                }
            }
            std::printf("\n");
        }
    }
}

TEST_CASE("time stretch quality sweep: drums", "[stretch][slow]")
{
    struct Loop {
        const char* name;
        double bpm;
        double pad;
    };
    const Loop loops[] = {{"drums120", 120.0, 0.0}, {"drums175", 175.0, 0.0}, {"drums+pad", 120.0, 0.12}};
    std::printf("\nDRUMS: hit correlation mean/worst (1: identical), worst pre-echo dB vs source, worst attack "
                "ratio, real-time x\n");
    for (const Loop& l : loops) {
        const auto loop = pun::test::drum_loop(rate, 2, l.bpm, true, l.pad);
        save(std::string(l.name) + "-source", *loop.sample);
        const auto src_mono = pun::test::mono_of(*loop.sample);
        for (const Method& m : methods()) {
            std::printf("%-10s %-11s", l.name, m.name);
            for (double r : ratios) {
                const Timed t = stretch(*loop.sample, r, m.settings);
                REQUIRE(t.out);
                const TimeMap map = TimeMap::uniform(loop.sample->frames(), r);
                std::vector<double> expected;
                for (auto h : loop.hits) {
                    expected.push_back(map.output_at(static_cast<double>(h)));
                }
                const auto out_mono = pun::test::mono_of(*t.out);
                const auto s = pun::test::score_transients(src_mono, loop.hits, out_mono, expected, rate);
                const double rtf = static_cast<double>(t.out->frames()) / rate / std::max(t.seconds, 1e-9);
                std::printf(" | %.3f %.3f %5.1f %4.2f %4.0fx", s.mean_correlation, s.worst_correlation,
                            s.worst_pre_echo_db, s.worst_attack_ratio, rtf);
                save(std::string(l.name) + "-" + m.name + "-x" + ratio_name(r), *t.out);
                if (std::string(m.name) == "pv" && r >= 0.5) {
                    CHECK(s.mean_correlation > 0.98);
                }
            }
            std::printf("\n");
        }
    }
}

TEST_CASE("time stretch quality sweep: stereo image", "[stretch][slow]")
{
    // L: a chord; R: the same chord at half level plus a sine of its own;
    // and a phase-inverted pair.
    const std::vector<double> chord = {261.6255653005986, 329.6275569128699, 391.99543598174927};
    const auto frames = static_cast<std::size_t>(2.0 * rate);
    const auto l = pun::test::tones(chord, rate, frames);
    auto r = pun::test::tones(chord, rate, frames, 0.3);
    const auto own = pun::test::tones(std::vector<double>{740.0}, rate, frames, 0.3);
    for (std::size_t i = 0; i < frames; ++i) {
        r[i] += own[i];
    }
    std::vector<float> inverted(l.size());
    for (std::size_t i = 0; i < l.size(); ++i) {
        inverted[i] = -l[i];
    }
    const auto mix = Sample::make_stereo(rate, l, r);
    const auto anti = Sample::make_stereo(rate, l, inverted);
    std::printf("\nSTEREO: L/R correlation (source %.3f), L-R level dB; inverted pair correlation (source -1)\n",
                pun::test::correlation(l, r));
    for (const Method& m : methods()) {
        std::printf("%-11s", m.name);
        for (double ratio : ratios) {
            const auto out = stretch(*mix, ratio, m.settings).out;
            const auto out_anti = stretch(*anti, ratio, m.settings).out;
            const double c = pun::test::correlation(pun::test::channel_span(*out, 0), pun::test::channel_span(*out, 1));
            const double level = pun::test::to_db(pun::test::rms(pun::test::channel_span(*out, 0)) /
                                                  pun::test::rms(pun::test::channel_span(*out, 1)));
            const double ca = pun::test::correlation(pun::test::channel_span(*out_anti, 0),
                                                     pun::test::channel_span(*out_anti, 1));
            std::printf(" | %.3f %5.2f %.3f", c, level, ca);
        }
        std::printf("\n");
    }
    std::printf("source L-R level dB %.2f\n", pun::test::to_db(pun::test::rms(l) / pun::test::rms(r)));
}

TEST_CASE("time stretch speed", "[stretch][slow]")
{
    // A 20 s stereo drums-and-pad loop, at 2x: the real-time factor (output
    // seconds per second of rendering).
    const auto loop = pun::test::drum_loop(rate, 10, 120.0, true, 0.12);
    {
        const auto start = std::chrono::steady_clock::now();
        const auto onsets = pun::engine::detect_stretch_transients(*loop.sample);
        const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        std::printf("onset detection: %zu onsets in %.1f s of source, %.3f s\n", onsets.size(),
                    static_cast<double>(loop.sample->frames()) / rate, s);
    }
    for (const Method& m : methods()) {
        for (double r : {0.5, 1.0, 2.0}) {
            const Timed t = stretch(*loop.sample, r, m.settings);
            std::printf("speed %-11s x%.1f: %.1f s stereo out in %.3f s: %.0fx real time\n", m.name, r,
                        static_cast<double>(t.out->frames()) / rate, t.seconds,
                        static_cast<double>(t.out->frames()) / rate / t.seconds);
        }
    }
}
