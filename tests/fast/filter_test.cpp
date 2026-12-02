// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The basic per-voice filter (issue #24, ADR 0025; as built: ADR 0057).

#include "support/offline_render.hpp"
#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/voice_filter.hpp>
#include <pun/engine/voice_pool.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <memory>
#include <numbers>
#include <random>
#include <span>
#include <vector>

using pun::engine::AmpEnvelopeSettings;
using pun::engine::Command;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::FilterSettings;
using pun::engine::FilterTargets;
using pun::engine::FilterType;
using pun::engine::ProjectSnapshot;
using pun::engine::VoiceFilter;
using pun::test::AudioBuffer;
using pun::test::BlockSizes;
using pun::test::OfflineRenderOptions;
using pun::test::Script;

namespace {

constexpr double rate = 48000.0;

FilterSettings filter(FilterType type, double cutoff, float reso = 0.0f, double env = 0.0)
{
    FilterSettings f;
    f.type = type;
    f.cutoff_hz = cutoff;
    f.resonance = reso;
    f.env_octaves = env;
    return f;
}

// Runs `in` through a filter at `t` (a mono voice at envelope level `level`),
// in its chunks; `retarget` (if set) gives new targets at each chunk.
template <typename Retarget>
std::vector<float> run(std::vector<float> in, const FilterTargets& t, float level, Retarget retarget)
{
    VoiceFilter f;
    f.start(t, level);
    std::vector<float> scratch(in.size());
    std::size_t done = 0;
    std::size_t chunk_index = 0;
    while (done < in.size()) {
        if (f.left() == 0) {
            f.begin_chunk(retarget(chunk_index++), level);
        }
        const auto n = static_cast<std::uint32_t>(std::min<std::size_t>(f.left(), in.size() - done));
        f.process<false>(in.data() + done, scratch.data(), n);
        done += n;
    }
    return in;
}

std::vector<float> run(std::vector<float> in, const FilterTargets& t, float level = 0.0f)
{
    return run(std::move(in), t, level, [&](std::size_t) { return t; });
}

double rms(std::span<const float> s)
{
    double sum = 0.0;
    for (const float x : s) {
        sum += static_cast<double>(x) * x;
    }
    return std::sqrt(sum / static_cast<double>(s.size()));
}

// The filter's steady-state gain at `freq`, in dB.
double gain_db(const FilterSettings& s, double freq, double sample_rate = rate)
{
    const auto frames = static_cast<std::size_t>(sample_rate); // 1 s; the last half measured
    const std::vector<float> in = pun::test::sine_wave(freq, sample_rate, frames, 0.25);
    const std::vector<float> out = run(in, VoiceFilter::targets(s, sample_rate));
    const auto tail = [&](const std::vector<float>& v) { return std::span<const float>(v).subspan(frames / 2); };
    return 20.0 * std::log10(rms(tail(out)) / rms(tail(in)));
}

double max_abs(std::span<const float> s)
{
    double m = 0.0;
    for (const float x : s) {
        m = std::max(m, static_cast<double>(std::fabs(x)));
    }
    return m;
}

// The largest |second difference|: a step or a kink stands out against a
// smooth signal.
double max_curvature(std::span<const float> s)
{
    double m = 0.0;
    for (std::size_t i = 2; i < s.size(); ++i) {
        m = std::max(m, static_cast<double>(std::fabs(s[i] - 2.0f * s[i - 1] + s[i - 2])));
    }
    return m;
}

// The largest |fourth difference| (+24 dB / octave): a step of J shows as up
// to 6 J, a 100 Hz sine at 48 kHz as 3e-8 of its amplitude.
double max_click(std::span<const float> s)
{
    double m = 0.0;
    for (std::size_t i = 4; i < s.size(); ++i) {
        const double d = static_cast<double>(s[i]) - 4.0 * s[i - 1] + 6.0 * s[i - 2] - 4.0 * s[i - 3] + s[i - 4];
        m = std::max(m, std::fabs(d));
    }
    return m;
}

AudioBuffer play(Engine& engine, std::int64_t frames, Script script = {}, BlockSizes blocks = BlockSizes::fixed(128),
                 std::uint32_t channels = 1)
{
    OfflineRenderOptions o;
    o.channels = channels;
    o.blocks = std::move(blocks);
    o.script = std::move(script);
    return pun::test::render_offline(engine, frames, o);
}

std::unique_ptr<ProjectSnapshot> a440(const FilterSettings& f, AmpEnvelopeSettings amp = {})
{
    auto s = pun::test::sampler_snapshot(pun::test::a440_sample(), 69, amp);
    s->zone.filter = f;
    return s;
}

AmpEnvelopeSettings sustain_at(float level)
{
    AmpEnvelopeSettings e;
    e.attack_seconds = 0.0;
    e.decay_seconds = 0.0;
    e.sustain_level = level;
    e.release_seconds = 0.030;
    return e;
}

} // namespace

TEST_CASE("filter LP, HP and BP sit at their -3 dB points", "[filter]")
{
    for (const double sr : {44100.0, 48000.0, 96000.0}) {
        for (const double fc : {100.0, 1000.0, 5000.0, 12000.0}) {
            INFO("rate " << sr << " cutoff " << fc);
            // 2-pole Butterworth (reso 0): -3 dB at the cutoff.
            CHECK(gain_db(filter(FilterType::low_pass, fc), fc, sr) == Catch::Approx(-3.01).margin(0.05));
            CHECK(gain_db(filter(FilterType::high_pass, fc), fc, sr) == Catch::Approx(-3.01).margin(0.05));
            // Far from the cutoff: passes, and 12 dB / octave or more below.
            CHECK(gain_db(filter(FilterType::low_pass, fc), fc / 8.0, sr) == Catch::Approx(0.0).margin(0.05));
            CHECK(gain_db(filter(FilterType::high_pass, fc), fc / 4.0, sr) < -23.0);
            if (fc * 8.0 < 0.45 * sr) {
                CHECK(gain_db(filter(FilterType::high_pass, fc), fc * 8.0, sr) == Catch::Approx(0.0).margin(0.05));
            }
            if (fc * 4.0 < 0.45 * sr) {
                CHECK(gain_db(filter(FilterType::low_pass, fc), fc * 4.0, sr) < -23.0);
            }
            // BP: 0 dB at the centre, -3 dB at fc (sqrt(1 + 1/4Q^2) +- 1/2Q),
            // Q 0.7071 (bilinear: exact on the prewarped axis, so measured
            // where they land after warping).
            const FilterSettings bp = filter(FilterType::band_pass, fc);
            CHECK(gain_db(bp, fc, sr) == Catch::Approx(0.0).margin(0.05));
            const double wc = std::tan(std::numbers::pi * fc / sr);
            for (const double edge : {std::sqrt(1.5) - std::sqrt(0.5), std::sqrt(1.5) + std::sqrt(0.5)}) {
                const double f = std::atan(wc * edge) * sr / std::numbers::pi;
                CHECK(gain_db(bp, f, sr) == Catch::Approx(-3.01).margin(0.05));
            }
        }
    }
}

TEST_CASE("filter resonance peaks at Q and narrows the band pass", "[filter]")
{
    CHECK(VoiceFilter::k_of(0.0) == Catch::Approx(std::sqrt(2.0)));
    CHECK(1.0 / VoiceFilter::k_of(1.0) == Catch::Approx(25.0));
    CHECK(1.0 / VoiceFilter::k_of(0.5) == Catch::Approx(std::sqrt(25.0 / std::sqrt(2.0))));
    for (const float reso : {0.25f, 0.5f, 0.75f, 1.0f}) {
        INFO("reso " << reso);
        const double q_db = 20.0 * std::log10(1.0 / VoiceFilter::k_of(reso));
        // LP and HP at the cutoff: Q.
        CHECK(gain_db(filter(FilterType::low_pass, 1000.0, reso), 1000.0) == Catch::Approx(q_db).margin(0.05));
        CHECK(gain_db(filter(FilterType::high_pass, 1000.0, reso), 1000.0) == Catch::Approx(q_db).margin(0.05));
        // BP stays at 0 dB at its centre, and gets narrower.
        CHECK(gain_db(filter(FilterType::band_pass, 1000.0, reso), 1000.0) == Catch::Approx(0.0).margin(0.05));
        CHECK(gain_db(filter(FilterType::band_pass, 1000.0, reso), 2000.0) <
              gain_db(filter(FilterType::band_pass, 1000.0, 0.0f), 2000.0) - 3.0);
    }
}

TEST_CASE("filter stays stable at full resonance under fast cutoff moves", "[filter]")
{
    // White noise at full scale, reso 1, the cutoff thrown across its whole
    // range every chunk (and the envelope +-10 octaves), each type.
    std::mt19937 rng(24);
    std::uniform_real_distribution<float> noise(-1.0f, 1.0f);
    std::vector<float> in(static_cast<std::size_t>(rate) * 2);
    for (float& x : in) {
        x = noise(rng);
    }
    std::fill(in.end() - static_cast<std::ptrdiff_t>(rate) / 2, in.end(), 0.0f); // then silence
    for (const FilterType type : {FilterType::low_pass, FilterType::high_pass, FilterType::band_pass}) {
        for (const float level : {0.0f, 1.0f}) {
            INFO("type " << static_cast<int>(type) << " level " << level);
            std::uniform_real_distribution<double> cutoff(20.0, 20000.0);
            std::uniform_real_distribution<double> env(-10.0, 10.0);
            const auto settled = VoiceFilter::targets(filter(type, 1000.0, 1.0f), rate);
            const std::size_t silence = (in.size() - static_cast<std::size_t>(rate) / 2) / VoiceFilter::chunk;
            const auto out = run(in, settled, level, [&](std::size_t c) {
                return c >= silence ? settled : VoiceFilter::targets(filter(type, cutoff(rng), 1.0f, env(rng)), rate);
            });
            bool finite = true;
            for (const float x : out) {
                finite = finite && std::isfinite(x);
            }
            CHECK(finite);
            // Bounded: a Q of 25 can ring up to ~Q times the input, no more.
            CHECK(max_abs(out) < 60.0);
            // And it dies away in the silence (no self-oscillation).
            CHECK(max_abs(std::span<const float>(out).last(2400)) < 1e-3);
        }
    }
}

TEST_CASE("filter cutoff steps glide without a zipper", "[filter]")
{
    // A 100 Hz sine through LP, the cutoff stepped 300 Hz -> 3 kHz and back,
    // reso 0.5. Smoothed, the output has no step (its fourth difference stays
    // near the sine's); the same SVF with g jumping on one frame does, as a
    // check that the measure sees one.
    const auto frames = static_cast<std::size_t>(rate);
    const std::vector<float> in = pun::test::sine_wave(100.0, rate, frames, 0.5);
    const auto low = VoiceFilter::targets(filter(FilterType::low_pass, 300.0, 0.5f), rate);
    const auto high = VoiceFilter::targets(filter(FilterType::low_pass, 3000.0, 0.5f), rate);
    const std::size_t step_chunk = 24000 / VoiceFilter::chunk;
    const std::size_t back_chunk = 36000 / VoiceFilter::chunk;
    const auto out = run(in, low, 0.0f, [&](std::size_t c) { return c >= step_chunk && c < back_chunk ? high : low; });
    const std::span<const float> s(out);

    std::vector<float> naive = in;
    double ic1 = 0.0;
    double ic2 = 0.0;
    const double k = VoiceFilter::k_of(0.5);
    for (std::size_t i = 0; i < naive.size(); ++i) {
        const double g = std::tan(std::numbers::pi * (i >= 24000 && i < 36000 ? 3000.0 : 300.0) / rate);
        const double a1 = 1.0 / (1.0 + g * (g + k));
        const double v3 = naive[i] - ic2;
        const double v1 = a1 * ic1 + g * a1 * v3;
        const double v2 = ic2 + g * a1 * ic1 + g * g * a1 * v3;
        ic1 = 2.0 * v1 - ic1;
        ic2 = 2.0 * v2 - ic2;
        naive[i] = static_cast<float>(v2);
    }
    const std::span<const float> n(naive);
    const double steady = max_click(s.subspan(12000, 8000));
    const double up = max_click(s.subspan(23000, 6000));
    const double down = max_click(s.subspan(35000, 6000));
    const double naive_up = max_click(n.subspan(23000, 6000));
    const double naive_down = max_click(n.subspan(35000, 6000));
    WARN("zipper (4th difference): steady " << steady << ", step up " << up << ", down " << down
                                             << "; unsmoothed up " << naive_up << ", down " << naive_down);
    CHECK(up < 1e-4);
    CHECK(down < 1e-4);
    CHECK(naive_up > 30.0 * up);
    CHECK(naive_down > 30.0 * down);
    // And the step lands: the 100 Hz passes at both cutoffs.
    CHECK(max_abs(s.subspan(30000, 4000)) == Catch::Approx(0.5).margin(0.01));
}
TEST_CASE("an open filter is within 0.15 dB of no filter up to 15 kHz", "[filter]")
{
    const FilterSettings open = filter(FilterType::low_pass, 20000.0, 0.0f, 0.0);
    for (const double sr : {44100.0, 48000.0}) {
        for (const double f : {20.0, 100.0, 1000.0, 5000.0, 10000.0, 15000.0}) {
            INFO("rate " << sr << " freq " << f);
            CHECK(std::fabs(gain_db(open, f, sr)) < 0.15);
        }
        CHECK(std::fabs(gain_db(open, 10000.0, sr)) < 0.02);
    }
    // In the engine: a 440 Hz note through LP 20 kHz against the filter off.
    Engine on(pun::test::manual_pitch_cache({}, 0));
    Engine off(pun::test::manual_pitch_cache({}, 0));
    on.prepare(rate, 512);
    off.prepare(rate, 512);
    on.publish(a440(open));
    off.publish(a440({}));
    const Script script = {{100, Command::make_note_on(69, 1.0f)}, {40000, Command::make_note_off(69)}};
    const AudioBuffer a = play(on, 48000, script);
    const AudioBuffer b = play(off, 48000, script);
    const std::span<const float> sa(a.channels[0]);
    const std::span<const float> sb(b.channels[0]);
    const double level_db = 20.0 * std::log10(rms(sa.subspan(4800, 30000)) / rms(sb.subspan(4800, 30000)));
    CHECK(std::fabs(level_db) < 0.001);
    double diff = 0.0;
    for (std::size_t i = 0; i < sa.size(); ++i) {
        diff = std::max(diff, static_cast<double>(std::fabs(sa[i] - sb[i])));
    }
    CHECK(diff < 0.015); // the phase lag at 440 Hz, ~0.011 rad
}

TEST_CASE("the filter off renders exactly as no filter, also after being on", "[filter]")
{
    Engine plain(pun::test::manual_pitch_cache({}, 0));
    Engine moved(pun::test::manual_pitch_cache({}, 0));
    plain.prepare(rate, 512);
    moved.prepare(rate, 512);
    plain.publish(a440({}));
    moved.publish(a440(filter(FilterType::low_pass, 800.0, 0.7f, 2.0)));
    const Script script = {{100, Command::make_note_on(69, 1.0f)}, {1000, Command::make_note_on(76, 0.8f)}};
    const AudioBuffer p1 = play(plain, 12000, script);
    const AudioBuffer m1 = play(moved, 12000, script);
    CHECK(m1.channels[0] != p1.channels[0]);
    moved.publish(a440({})); // off again: glides back to the input, then unfiltered
    const AudioBuffer p2 = play(plain, 24000);
    const AudioBuffer m2 = play(moved, 24000);
    const std::span<const float> sp(p2.channels[0]);
    const std::span<const float> sm(m2.channels[0]);
    CHECK(max_curvature(sm.first(4800)) < 0.1);
    // After the glide (5 ms one-pole, landing within 1e-4 in ~50 ms):
    // bit-exact.
    CHECK(std::equal(sp.begin() + 4800, sp.end(), sm.begin() + 4800));
    CHECK(moved.voices().info(0).filter_cutoff_hz == 0.0);
}

TEST_CASE("the filter envelope sweeps the cutoff in octaves", "[filter]")
{
    for (const double env : {3.0, -2.0, 0.0}) {
        for (const float sustain : {1.0f, 0.5f}) {
            INFO("env " << env << " sustain " << sustain);
            Engine engine(pun::test::manual_pitch_cache({}, 0));
            engine.prepare(rate, 512);
            FilterSettings f = filter(FilterType::low_pass, 500.0, 0.2f, env);
            f.envelope = sustain_at(sustain); // its own envelope (ADR 0174), not the amp's
            engine.publish(a440(f, sustain_at(0.25f)));
            (void)play(engine, 4800, {{0, Command::make_note_on(69, 0.6f)}}); // velocity does not count
            const double expected = 500.0 * std::exp2(env * sustain);
            CHECK(engine.voices().info(0).filter_cutoff_hz == Catch::Approx(expected).epsilon(1e-6));
        }
    }
    // Clamped to the range.
    Engine engine(pun::test::manual_pitch_cache({}, 0));
    engine.prepare(rate, 512);
    FilterSettings up = filter(FilterType::high_pass, 5000.0, 0.0f, 10.0);
    up.envelope = sustain_at(1.0f);
    engine.publish(a440(up, sustain_at(1.0f)));
    (void)play(engine, 4800, {{0, Command::make_note_on(69, 1.0f)}});
    CHECK(engine.voices().info(0).filter_cutoff_hz == Catch::Approx(20000.0).epsilon(1e-6));
    FilterSettings down = up;
    down.env_octaves = -10.0;
    engine.publish(a440(down, sustain_at(1.0f)));
    (void)play(engine, 48000);
    CHECK(engine.voices().info(0).filter_cutoff_hz == Catch::Approx(20.0).epsilon(1e-4));
}

TEST_CASE("a filtered render is the same however it is split into blocks", "[filter]")
{
    AmpEnvelopeSettings amp;
    amp.attack_seconds = 0.05;
    amp.decay_seconds = 0.1;
    amp.sustain_level = 0.3f;
    amp.release_seconds = 0.2;
    // Root and live (un-cached) keys.
    const Script script = {{10, Command::make_note_on(69, 1.0f)},  {3000, Command::make_note_on(64, 0.7f)},
                           {9000, Command::make_note_off(69)},      {15000, Command::make_note_on(69, 1.0f)},
                           {20000, Command::make_note_off(64)},     {26000, Command::make_note_off(69)}};
    std::vector<float> reference;
    for (const bool random_blocks : {false, true}) {
        Engine engine(pun::test::manual_pitch_cache({}, 0));
        engine.prepare(rate, 512);
        engine.publish(a440(filter(FilterType::band_pass, 900.0, 0.8f, 3.0), amp));
        const AudioBuffer out =
            play(engine, 40000, script, random_blocks ? BlockSizes::random(1, 512, 5) : BlockSizes::fixed(128));
        if (!random_blocks) {
            reference = out.channels[0];
        } else {
            CHECK(out.channels[0] == reference);
        }
    }
}

TEST_CASE("a mono note's filter feeds both channels the same", "[filter]")
{
    Engine engine(pun::test::manual_pitch_cache({}, 0));
    engine.prepare(rate, 512);
    engine.publish(a440(filter(FilterType::low_pass, 2000.0, 0.5f)));
    const AudioBuffer out = play(engine, 9600, {{0, Command::make_note_on(69, 1.0f)}}, BlockSizes::fixed(128), 2);
    CHECK(out.channels[0] == out.channels[1]);
    CHECK(max_abs(out.channels[0]) > 0.5);
}

TEST_CASE("filter changes every block run under the audio-thread guard", "[filter][realtime][rt-guard]")
{
    pun::test::ViolationLog log;
    {
        EngineConfig config = pun::test::manual_pitch_cache({}, 0);
        config.voices = 4; // steals: the filter moves with a stolen note
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        config.housekeeping_period = std::chrono::milliseconds{1};
        Engine engine(config);
        engine.prepare(rate, 256);
        const auto sample = pun::test::a440_sample();
        std::vector<float> left(256);
        std::vector<float> right(256);
        float* channels[] = {left.data(), right.data()};
        BlockSizes blocks = BlockSizes::random(1, 256, 9);
        const FilterType types[] = {FilterType::off, FilterType::low_pass, FilterType::high_pass,
                                    FilterType::band_pass};
        for (int i = 0; i < 2000; ++i) {
            if (i % 3 == 0) {
                auto s = pun::test::sampler_snapshot(sample, 69);
                s->zone.filter = filter(types[(i / 30) % 4], 20.0 * std::exp2((i % 100) * 0.1), 0.01f * static_cast<float>(i % 101),
                                        (i % 21) - 10.0);
                engine.publish(std::move(s));
            }
            if (i % 5 == 0) {
                (void)engine.push_command(Command::make_note_on(static_cast<std::uint8_t>(69 + i % 3), 0.8f,
                                                                static_cast<std::uint32_t>(i % 100)));
            }
            if (i % 13 == 0) {
                (void)engine.push_command(Command::make_note_off(static_cast<std::uint8_t>(69 + i % 3), 0));
            }
            engine.render(channels, 2, blocks.next());
            pun::engine::Event e{};
            while (engine.pop_event(e)) {
            }
            for (const float x : left) {
                REQUIRE(std::isfinite(x));
            }
        }
        CHECK(engine.voices().steals() > 0);
    }
    CHECK(log.total() == 0);
}

TEST_CASE("a note's filter rings out over 1 ms instead of being cut", "[filter]")
{
    // LP 300 Hz at full resonance rings at ~0.06 when the 30 ms release ends
    // the voice. Cut there, that is a step of 0.06; faded, the last sample is
    // near 0 and no frame-to-frame step comes near it.
    Engine engine(pun::test::manual_pitch_cache({}, 0));
    engine.set_master_limit_on(false); // timing / bit-exact MAIN: no limiter delay (issue #51)
    engine.prepare(rate, 512);
    AmpEnvelopeSettings amp; // the 30 ms Release this test was written for (ADR 0195 made 200 ms the default)
    amp.release_seconds = 0.030;
    engine.publish(a440(filter(FilterType::low_pass, 300.0, 1.0f), amp));
    const AudioBuffer out =
        play(engine, 24000, {{0, Command::make_note_on(69, 1.0f)}, {12000, Command::make_note_off(69)}});
    const std::span<const float> s(out.channels[0]);
    const auto release = static_cast<std::size_t>(0.030 * rate);
    std::size_t last = 0;
    double step = 0.0; // around the end of the voice (the release ends at 0)
    for (std::size_t i = 1; i < s.size(); ++i) {
        if (s[i] != 0.0f) {
            last = i;
        }
        if (i > 12000 + release - 100) {
            step = std::max(step, static_cast<double>(std::fabs(s[i] - s[i - 1])));
        }
    }
    CHECK(last == 12000 + release + engine.voices().declick_frames() - 3); // the tail's last non-zero frame
    CHECK(std::fabs(s[last]) < 1e-3);
    CHECK(step < 0.01);
    CHECK(engine.voices().active_voices() == 0);
}
