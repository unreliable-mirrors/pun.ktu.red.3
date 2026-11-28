// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Time-stretch (issue #187, ADR 0209): our own offline stretcher. A source
// and a time map give a stretched copy of exactly the map's length, with
// the pitch kept, drum hits sharp and the stereo image unchanged; it can be
// cancelled from another thread and renders the same every time. The
// quality sweep with the full measurements is in the slow suite
// (slow/time_stretch_quality_test.cpp).

#include "support/signal_analysis.hpp"
#include "support/stretch_analysis.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/sample.hpp>
#include <pun/engine/time_stretch.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <span>
#include <stdexcept>
#include <thread>
#include <vector>

using pun::engine::Sample;
using pun::engine::StretchMethod;
using pun::engine::StretchRender;
using pun::engine::StretchSettings;
using pun::engine::TimeMap;
using pun::engine::TimeMapPoint;
using pun::engine::detect_stretch_transients;
using pun::engine::render_time_stretched;

namespace {

constexpr double rate = 48000.0;

StretchSettings wsola()
{
    StretchSettings s;
    s.method = StretchMethod::wsola;
    return s;
}

const std::vector<double> chord = {261.6255653005986, 329.6275569128699, 391.99543598174927};

} // namespace

TEST_CASE("time map: checks its points and maps both ways", "[stretch]")
{
    CHECK_THROWS_AS(TimeMap({{0.0, 0.0}}), std::invalid_argument);
    CHECK_THROWS_AS(TimeMap({{1.0, 0.0}, {10.0, 10.0}}), std::invalid_argument);
    CHECK_THROWS_AS(TimeMap({{0.0, 0.0}, {10.0, 5.0}, {9.0, 12.0}}), std::invalid_argument);
    CHECK_THROWS_AS(TimeMap({{0.0, 0.0}, {10.0, 5.0}, {12.0, 5.0}}), std::invalid_argument);
    CHECK_THROWS_AS(TimeMap::uniform(100, 0.0), std::invalid_argument);

    const TimeMap map({{0.0, 0.0}, {100.0, 50.0}, {200.0, 250.0}});
    CHECK(map.output_frames() == 250);
    CHECK(map.output_at(50.0) == 25.0);
    CHECK(map.output_at(150.0) == 150.0);
    CHECK(map.source_at(150.0) == 150.0);
    CHECK(map.source_at(25.0) == 50.0);
    CHECK(map.output_at(210.0) == 260.0); // slope 1 past the end
    CHECK(TimeMap::uniform(1000, 1.5).output_frames() == 1500);
    CHECK(TimeMap::uniform(3, 0.1).output_frames() == 1);
    CHECK(TimeMap::to_length(1000, 777).output_frames() == 777);
}

TEST_CASE("time stretch: the output length is exact", "[stretch]")
{
    const auto mono = Sample::make_mono(rate, pun::test::tones(chord, rate, 12345));
    const auto stereo = Sample::make_stereo(rate, pun::test::tones(chord, rate, 12345),
                                            pun::test::tones(std::vector<double>{500.0}, rate, 12345));
    const auto tiny = Sample::make_mono(rate, std::vector<float>{0.5f});
    for (const StretchSettings& settings : {StretchSettings{}, wsola()}) {
        for (double ratio : {0.25, 0.5, 0.7071, 1.0, 1.333, 2.0, 3.7}) {
            const TimeMap map = TimeMap::uniform(mono->frames(), ratio);
            const auto a = render_time_stretched(*mono, map, settings);
            const auto b = render_time_stretched(*stereo, map, settings);
            REQUIRE(a);
            REQUIRE(b);
            CHECK(a->frames() == std::llround(12345.0 * ratio));
            CHECK(b->frames() == a->frames());
            CHECK(b->channel_count() == 2);
            CHECK(a->sample_rate() == rate);
        }
        const auto c = render_time_stretched(*mono, TimeMap::to_length(mono->frames(), 48000), settings);
        CHECK(c->frames() == 48000);
        const auto d = render_time_stretched(*tiny, TimeMap::to_length(1, 100), settings);
        CHECK(d->frames() == 100);
    }
}

TEST_CASE("time stretch: at ratio 1 the copy is the source", "[stretch]")
{
    const auto loop = pun::test::drum_loop(rate, 1, 120.0, true, 0.1);
    const auto out = render_time_stretched(*loop.sample, TimeMap::uniform(loop.sample->frames(), 1.0));
    REQUIRE(out->frames() == loop.sample->frames());
    double error = 0.0;
    double total = 0.0;
    for (std::uint32_t c = 0; c < 2; ++c) {
        for (std::int64_t i = 0; i < out->frames(); ++i) {
            const double d = out->channel(c)[i] - loop.sample->channel(c)[i];
            error += d * d;
            total += static_cast<double>(loop.sample->channel(c)[i]) * loop.sample->channel(c)[i];
        }
    }
    const double db = 10.0 * std::log10(error / total);
    std::printf("ratio 1: error %.1f dB\n", db);
    CHECK(db < -100.0);
}

TEST_CASE("time stretch: tones and chords keep their pitch", "[stretch]")
{
    const auto frames = static_cast<std::size_t>(1.0 * rate);
    const std::vector<double> sine = {440.0};
    const auto a440 = Sample::make_mono(rate, pun::test::tones(sine, rate, frames));
    const auto triad = Sample::make_mono(rate, pun::test::tones(chord, rate, frames));
    for (double ratio : {0.5, 0.75, 1.5, 2.0, 3.0}) {
        const auto s = render_time_stretched(*a440, TimeMap::uniform(a440->frames(), ratio));
        const auto c = render_time_stretched(*triad, TimeMap::uniform(triad->frames(), ratio));
        const auto ss = pun::test::score_tones(pun::test::channel_span(*s, 0), sine, rate);
        const auto cs = pun::test::score_tones(pun::test::channel_span(*c, 0), chord, rate);
        std::printf("x%.2f: sine %.3f cents, residual %.1f dB, warble %.2f dB; chord %.3f cents, residual %.1f dB, "
                    "warble %.2f dB\n",
                    ratio, ss.worst_cents, ss.residual_db, ss.warble_db, cs.worst_cents, cs.residual_db, cs.warble_db);
        CHECK(ss.worst_cents < 1.0);
        CHECK(cs.worst_cents < 1.0);
        CHECK(ss.residual_db < -40.0);
        CHECK(cs.residual_db < -30.0);
        CHECK(ss.warble_db < 0.2);
        CHECK(cs.warble_db < 0.5);
    }
}

TEST_CASE("time stretch: drum hits stay sharp", "[stretch]")
{
    const auto loop = pun::test::drum_loop(rate, 1, 120.0, false);
    const auto source = pun::test::mono_of(*loop.sample);
    for (double ratio : {0.5, 0.8, 1.5, 2.0}) {
        const TimeMap map = TimeMap::uniform(loop.sample->frames(), ratio);
        const auto out = render_time_stretched(*loop.sample, map);
        std::vector<double> expected;
        for (auto h : loop.hits) {
            expected.push_back(map.output_at(static_cast<double>(h)));
        }
        const auto s = pun::test::score_transients(source, loop.hits, pun::test::mono_of(*out), expected, rate);
        std::printf("drums x%.2f: correlation %.4f (worst %.4f, lag %.2f ms), pre-echo worst %.1f dB, attack worst "
                    "%.3f\n",
                    ratio, s.mean_correlation, s.worst_correlation, s.worst_lag_ms, s.worst_pre_echo_db,
                    s.worst_attack_ratio);
        CHECK(s.mean_correlation > 0.98);
        CHECK(s.worst_correlation > 0.95);
        CHECK(std::fabs(s.worst_lag_ms) < 0.1);
        CHECK(s.worst_pre_echo_db < 6.0);
        CHECK(s.worst_attack_ratio > 0.9);
    }
}

TEST_CASE("time stretch: onsets are found where the hits are", "[stretch]")
{
    const auto loop = pun::test::drum_loop(rate, 1, 120.0, false);
    const auto found = detect_stretch_transients(*loop.sample);
    // Every hit but the first (frame 0, the attack, isn't listed).
    REQUIRE(found.size() == loop.hits.size() - 1);
    for (std::size_t i = 0; i < found.size(); ++i) {
        CHECK(std::llabs(found[i] - loop.hits[i + 1]) <= static_cast<std::int64_t>(0.002 * rate));
    }
    const auto steady = Sample::make_mono(rate, pun::test::tones(chord, rate, static_cast<std::size_t>(rate)));
    const auto none = detect_stretch_transients(*steady);
    for (auto f : none) {
        std::printf("steady chord: onset at %lld\n", static_cast<long long>(f));
    }
    CHECK(none.empty());
}

TEST_CASE("time stretch: the stereo image is kept", "[stretch]")
{
    const auto frames = static_cast<std::size_t>(1.0 * rate);
    const auto l = pun::test::tones(chord, rate, frames);
    auto r = pun::test::tones(chord, rate, frames, 0.3);
    const auto own = pun::test::tones(std::vector<double>{740.0}, rate, frames, 0.3);
    std::vector<float> inverted(frames);
    for (std::size_t i = 0; i < frames; ++i) {
        r[i] += own[i];
        inverted[i] = -l[i];
    }
    const auto mix = Sample::make_stereo(rate, l, r);
    const auto anti = Sample::make_stereo(rate, l, inverted);
    const auto drums = pun::test::drum_loop(rate, 1, 120.0, true).sample;
    const double source_corr = pun::test::correlation(l, r);
    const double source_level = pun::test::to_db(pun::test::rms(l) / pun::test::rms(r));
    const double drums_corr =
        pun::test::correlation(pun::test::channel_span(*drums, 0), pun::test::channel_span(*drums, 1));
    for (double ratio : {0.5, 1.5, 2.0}) {
        const auto out = render_time_stretched(*mix, TimeMap::uniform(mix->frames(), ratio));
        const auto out_anti = render_time_stretched(*anti, TimeMap::uniform(anti->frames(), ratio));
        const auto out_drums = render_time_stretched(*drums, TimeMap::uniform(drums->frames(), ratio));
        const auto L = pun::test::channel_span(*out, 0);
        const auto R = pun::test::channel_span(*out, 1);
        const double corr = pun::test::correlation(L, R);
        const double level = pun::test::to_db(pun::test::rms(L) / pun::test::rms(R));
        const double anti_corr =
            pun::test::correlation(pun::test::channel_span(*out_anti, 0), pun::test::channel_span(*out_anti, 1));
        const double dcorr =
            pun::test::correlation(pun::test::channel_span(*out_drums, 0), pun::test::channel_span(*out_drums, 1));
        std::printf("stereo x%.2f: correlation %.4f (source %.4f), level %.3f dB (source %.3f), inverted %.5f, "
                    "drums %.4f (source %.4f)\n",
                    ratio, corr, source_corr, level, source_level, anti_corr, dcorr, drums_corr);
        CHECK(std::fabs(corr - source_corr) < 0.02);
        CHECK(std::fabs(level - source_level) < 0.3);
        CHECK(anti_corr < -0.999);
        CHECK(std::fabs(dcorr - drums_corr) < 0.02);
    }
}

TEST_CASE("time stretch: a piecewise time map puts each point where it says", "[stretch]")
{
    // A tone with a click at each map point; three segments at 0.6x, 1.8x
    // and 1x. Each click lands on its point; the tone keeps its pitch in
    // each segment.
    const auto frames = static_cast<std::size_t>(1.5 * rate);
    auto audio = pun::test::tones(std::vector<double>{330.0}, rate, frames, 0.3);
    const std::vector<double> marks = {0.4 * rate, 0.9 * rate};
    for (double m : marks) {
        for (std::size_t i = 0; i < 48; ++i) {
            audio[static_cast<std::size_t>(m) + i] += static_cast<float>(0.6 * std::exp(-static_cast<double>(i) / 8.0));
        }
    }
    const auto source = Sample::make_mono(rate, audio);
    const double end = static_cast<double>(frames);
    const TimeMap map({{0.0, 0.0}, {marks[0], 0.6 * marks[0]}, {marks[1], 0.6 * marks[0] + 1.8 * (marks[1] - marks[0])},
                       {end, 0.6 * marks[0] + 1.8 * (marks[1] - marks[0]) + (end - marks[1])}});
    for (const StretchSettings& settings : {StretchSettings{}, wsola()}) {
        const auto out = render_time_stretched(*source, map, settings);
        REQUIRE(out->frames() == map.output_frames());
        const auto o = pun::test::channel_span(*out, 0);
        const std::vector<std::int64_t> hits = {static_cast<std::int64_t>(marks[0]), static_cast<std::int64_t>(marks[1])};
        const std::vector<double> expected = {map.points()[1].output, map.points()[2].output};
        const auto s = pun::test::score_transients(audio, hits, o, expected, rate);
        std::printf("piecewise (%s): click correlation worst %.4f, lag %.3f ms\n",
                    settings.method == StretchMethod::wsola ? "wsola" : "pv", s.worst_correlation, s.worst_lag_ms);
        CHECK(s.worst_correlation > 0.95);
        CHECK(std::fabs(s.worst_lag_ms) < 0.1);
        // Pitch in the middle of each segment.
        const double bounds[] = {0.0, map.points()[1].output, map.points()[2].output, map.points()[3].output};
        for (int seg = 0; seg < 3; ++seg) {
            const auto len = static_cast<std::size_t>(0.1 * rate);
            const auto mid = static_cast<std::size_t>(0.5 * (bounds[seg] + bounds[seg + 1])) - len / 2;
            const double f = pun::test::peak_frequency(o.subspan(mid, len), rate, 320.0, 340.0);
            CHECK(std::fabs(pun::test::cents_between(f, 330.0)) < 3.0);
        }
    }
}

TEST_CASE("time stretch: renders are deterministic", "[stretch]")
{
    const auto loop = pun::test::drum_loop(rate, 1, 120.0, true, 0.1);
    for (const StretchSettings& settings : {StretchSettings{}, wsola()}) {
        const TimeMap map = TimeMap::uniform(loop.sample->frames(), 1.37);
        const auto a = render_time_stretched(*loop.sample, map, settings);
        const auto b = render_time_stretched(*loop.sample, map, settings);
        REQUIRE(a->frames() == b->frames());
        for (std::uint32_t c = 0; c < 2; ++c) {
            CHECK(std::equal(a->channel(c), a->channel(c) + a->frames(), b->channel(c)));
        }
    }
}

TEST_CASE("time stretch: a render reports progress and can be cancelled from another thread", "[stretch]")
{
    // A finished render: progress only grows and ends at 1.
    {
        const auto source = Sample::make_mono(rate, pun::test::tones(chord, rate, static_cast<std::size_t>(rate)));
        std::vector<double> seen;
        const auto out = render_time_stretched(*source, TimeMap::uniform(source->frames(), 2.0), {}, {},
                                               [&](double p) { seen.push_back(p); });
        REQUIRE(out);
        REQUIRE(seen.size() > 3);
        CHECK(std::is_sorted(seen.begin(), seen.end()));
        CHECK(seen.front() == 0.0);
        CHECK(seen.back() == 1.0);
    }
    // Cancelled before it runs.
    {
        StretchRender job(Sample::make_mono(rate, std::vector<float>(1000, 0.1f)), TimeMap::uniform(1000, 2.0));
        job.cancel();
        CHECK(job.run() == nullptr);
    }
    // Cancelled from another thread while it runs (a 60 s stereo source
    // at 4x: far longer than the test waits).
    {
        const auto frames = static_cast<std::size_t>(60.0 * rate);
        const auto audio = pun::test::tones(chord, rate, frames);
        StretchRender job(Sample::make_stereo(rate, audio, audio), TimeMap::uniform(static_cast<std::int64_t>(frames), 4.0));
        std::atomic<bool> finished{false};
        std::shared_ptr<const Sample> result = std::make_shared<const Sample>(
            rate, std::vector<std::span<const float>>{std::span<const float>(audio.data(), 1)});
        std::thread worker([&] {
            result = job.run();
            finished.store(true);
        });
        while (job.progress() < 0.06) {
            std::this_thread::yield();
        }
        const double at_cancel = job.progress();
        const auto start = std::chrono::steady_clock::now();
        job.cancel();
        worker.join();
        const double waited = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        std::printf("cancel: at progress %.3f, stopped in %.1f ms\n", at_cancel, waited * 1000.0);
        CHECK(finished.load());
        CHECK(result == nullptr);
        CHECK(at_cancel < 1.0);
        CHECK(waited < 0.5);
    }
}
