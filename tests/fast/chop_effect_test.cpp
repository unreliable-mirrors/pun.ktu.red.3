// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// CHOP, a TRACK FX (issue #337, ADR 0369): the steps against the bar grid at
// every RATE and in 3/4, SWING, the edges and SMOOTH, DEPTH, tempo and meter
// changes, PLAY and STOP, jumps, block sizes, the read-out, EXPORT,
// modulation, duplicating, and the audio thread.

#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/chop_effect.hpp>
#include <pun/engine/clip.hpp>
#include <pun/engine/effect.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/export_render.hpp>
#include <pun/engine/fx_chain.hpp>
#include <pun/engine/mod_params.hpp>
#include <pun/engine/scene.hpp>
#include <pun/engine/set_state.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <string>
#include <vector>

using namespace pun::engine;

namespace {

using C = ChopEffect;

constexpr double rate = 48000.0;
constexpr std::uint32_t block = 128;
constexpr float not_a_number = std::numeric_limits<float>::quiet_NaN();

std::uint16_t bits(const std::string& text)
{
    unsigned b = 0;
    for (std::size_t i = 0; i < text.size(); ++i) {
        b |= text[i] == 'x' ? 1u << i : 0u;
    }
    return static_cast<std::uint16_t>(b);
}

bool on_at(std::uint16_t steps, int step)
{
    return ((steps >> (step % 16)) & 1) != 0;
}

// USER's `steps`.
EffectParams params(int rate_index, std::uint16_t steps, float depth = 1.0f, float smooth = 0.5f, float swing = 0.0f)
{
    EffectParams p = default_effect_params(EffectType::chop);
    p.values[C::rate] = static_cast<float>(rate_index);
    p.values[C::pattern] = static_cast<float>(C::pattern_user);
    p.values[C::steps] = static_cast<float>(steps);
    p.values[C::depth] = depth;
    p.values[C::smooth] = smooth;
    p.values[C::swing] = swing;
    return p;
}

EffectTime time_at(double beat, double bpm, std::uint32_t beats_per_bar = 4)
{
    EffectTime t;
    t.beat_position = beat;
    t.beats_per_frame = bpm / (60.0 * rate);
    t.beats_per_bar = beats_per_bar;
    return t;
}

// The gain per frame of `e` over `frames` from grid beat `beat`, in blocks.
std::vector<float> gains(C& e, const EffectParams& p, std::size_t frames, double bpm = 120.0, double beat = 0.0,
                         std::uint32_t step = block, std::uint32_t beats_per_bar = 4)
{
    std::vector<float> l(frames, 1.0f);
    std::vector<float> r(frames, 1.0f);
    for (std::size_t at = 0; at < frames; at += step) {
        e.set_params(p);
        e.set_time(time_at(beat + static_cast<double>(at) * bpm / (60.0 * rate), bpm, beats_per_bar));
        e.process(l.data() + at, r.data() + at, static_cast<std::uint32_t>(std::min<std::size_t>(step, frames - at)));
    }
    CHECK(l == r);
    return l;
}

std::vector<float> gains(const EffectParams& p, std::size_t frames, double bpm = 120.0, double beat = 0.0,
                         std::uint32_t step = block, std::uint32_t beats_per_bar = 4)
{
    C e;
    e.prepare(rate, block);
    return gains(e, p, frames, bpm, beat, step, beats_per_bar);
}

float largest_step(const std::vector<float>& v)
{
    float step = 0.0f;
    for (std::size_t i = 1; i < v.size(); ++i) {
        step = std::max(step, std::fabs(v[i] - v[i - 1]));
    }
    return step;
}

float worst_difference(const std::vector<float>& a, const std::vector<float>& b)
{
    REQUIRE(a.size() == b.size());
    float worst = 0.0f;
    for (std::size_t i = 0; i < a.size(); ++i) {
        worst = std::max(worst, std::fabs(a[i] - b[i]));
    }
    return worst;
}

// An uneven pattern: no shift of it by a step is itself.
const std::uint16_t uneven = bits("x-xx---x--xxxx-x");

// ---- The engine ----

EngineConfig manual_config()
{
    EngineConfig config = pun::test::manual_pitch_cache({}, 12);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    return config;
}

void set_chop(Engine& engine, std::size_t track, std::size_t slot, const EffectParams& p)
{
    REQUIRE(engine.set_track_fx(track, slot, EffectType::chop));
    for (std::size_t i = 0; i < effect_param_count; ++i) {
        REQUIRE(engine.set_track_fx_param(track, slot, i, p.values[i]));
    }
}

void publish_dc(Engine& engine, std::size_t track, float value, std::size_t frames)
{
    engine.publish(track, pun::test::sampler_snapshot(pun::test::dc_sample(value, frames), 60,
                                                      pun::test::instant_envelope()));
}

void render(Engine& engine, float* left, float* right, std::uint32_t frames)
{
    float* outputs[] = {left, right};
    engine.render(outputs, 2, frames);
    Event e{};
    while (engine.pop_event(e)) {
    }
}

struct At {
    std::int64_t frame;
    Command command;
};

// What an engine plays: a DC note on T1 from its first frame, with `commands`
// at their frames, in blocks of `step`. No CHOP without `p`.
std::vector<float> played(const EffectParams* p, std::size_t frames, std::uint32_t step, std::vector<At> commands = {})
{
    Engine engine(manual_config());
    engine.set_master_limit_on(false);
    engine.prepare(rate, 512);
    publish_dc(engine, 0, 0.5f, frames + 4800);
    if (p != nullptr) {
        set_chop(engine, 0, 0, *p);
    }
    commands.insert(commands.begin(), At{0, Command::make_note_on(60, 1.0f, 0, 0)});
    std::vector<float> left(frames);
    std::vector<float> right(frames);
    for (std::size_t at = 0; at < frames; at += step) {
        const auto n = static_cast<std::uint32_t>(std::min<std::size_t>(step, frames - at));
        for (At& c : commands) {
            if (c.frame >= static_cast<std::int64_t>(at) && c.frame < static_cast<std::int64_t>(at + n)) {
                c.command.sample_offset = static_cast<std::uint32_t>(c.frame - static_cast<std::int64_t>(at));
                REQUIRE(engine.push_command(c.command));
            }
        }
        render(engine, left.data() + at, right.data() + at, n);
    }
    return left;
}

// The CHOP's gain per frame in an engine: its output over the same without it.
std::vector<float> engine_gains(const EffectParams& p, std::size_t frames, std::uint32_t step,
                                const std::vector<At>& commands = {})
{
    auto v = played(&p, frames, step, commands);
    const float level = played(nullptr, 4800, 128)[4000];
    REQUIRE(level > 0.1f);
    for (float& x : v) {
        x /= level;
    }
    return v;
}

} // namespace

TEST_CASE("chop: type, defaults, rates, presets and modulation specs", "[fx][chop]")
{
    CHECK(valid_effect_type(EffectType::chop));
    CHECK(std::string(effect_type_name(EffectType::chop)) == "CHOP");
    CHECK(dynamic_cast<C*>(make_effect(EffectType::chop).get()) != nullptr);
    CHECK(default_effect_mix(EffectType::chop) == 1.0f);

    const EffectParams d = default_effect_params(EffectType::chop);
    CHECK(C::rate_of(d) == 2); // 1/16
    CHECK(C::pattern_of(d) == 1);
    CHECK(C::steps_of(d) == bits("x-x-x-x-x-x-x-x-"));
    CHECK(C::user_steps_of(d) == C::steps_of(d));
    CHECK(d.values[C::depth] == 1.0f);
    CHECK(d.values[C::smooth] == 5.0f);
    CHECK(d.values[C::swing] == 0.0f);

    const std::array<double, 6> beats{0.5, 1.0 / 3.0, 0.25, 1.0 / 6.0, 0.125, 1.0 / 12.0};
    const std::array<const char*, 6> names{"1/8", "1/8T", "1/16", "1/16T", "1/32", "1/32T"};
    for (int i = 0; i < C::rate_count; ++i) {
        CHECK(C::rate_beats(i) == Catch::Approx(beats[static_cast<std::size_t>(i)]));
        CHECK(std::string(C::rate_name(i)) == names[static_cast<std::size_t>(i)]);
    }
    CHECK(std::string(C::rate_name(6)) == "?");

    CHECK(std::string(C::pattern_name(0)) == "USER");
    CHECK(std::string(C::pattern_name(9)) == "?");
    CHECK(C::preset_steps(0) == 0);
    CHECK(C::preset_steps(9) == 0);
    for (int a = 1; a <= C::preset_count; ++a) {
        CHECK(std::string(C::pattern_name(a)) != "?");
        CHECK(C::preset_steps(a) != 0);
        CHECK(C::preset_steps(a) != 0xFFFF);
        for (int b = 1; b < a; ++b) {
            CHECK(C::preset_steps(a) != C::preset_steps(b));
        }
    }

    const auto spec = [](std::size_t i) { return effect_mod_spec(EffectType::chop, i); };
    for (const std::size_t i : {C::rate, C::pattern, C::depth, C::smooth, C::swing}) {
        REQUIRE(spec(i) != nullptr);
    }
    CHECK(spec(C::rate)->max == 5.0f);
    CHECK(spec(C::pattern)->max == 8.0f);
    CHECK(spec(C::smooth)->curve == ModCurve::log);
    CHECK(spec(C::swing)->max == 0.75f);
    CHECK(spec(C::steps) == nullptr);
    CHECK(spec(6) == nullptr);
}

TEST_CASE("chop: out-of-range settings are clamped, and every pattern fits its parameter", "[fx][chop]")
{
    EffectParams p = params(99, 0);
    p.values[C::pattern] = 99.0f;
    p.values[C::steps] = 1e9f;
    CHECK(C::rate_of(p) == 5);
    CHECK(C::pattern_of(p) == 8);
    CHECK(C::user_steps_of(p) == 0xFFFF);
    p.values[C::rate] = -3.0f;
    p.values[C::pattern] = -3.0f;
    p.values[C::steps] = -3.0f;
    CHECK(C::rate_of(p) == 0);
    CHECK(C::pattern_of(p) == 0);
    CHECK(C::steps_of(p) == 0);
    p.values.fill(not_a_number);
    CHECK(C::rate_of(p) == C::default_rate);
    CHECK(C::steps_of(p) == C::preset_steps(C::default_pattern));
    CHECK(gains(p, 24000) == gains(default_effect_params(EffectType::chop), 24000));

    unsigned wrong = 0;
    for (unsigned s = 0; s <= 0xFFFFu; ++s) {
        EffectParams q;
        q.values[C::steps] = static_cast<float>(s);
        wrong += C::steps_of(q) == s ? 0u : 1u;
    }
    CHECK(wrong == 0);

    // DEPTH, SMOOTH and SWING past their ends are the ends.
    CHECK(gains(params(2, uneven, 7.0f, 900.0f, 4.0f), 48000) == gains(params(2, uneven, 1.0f, 50.0f, 0.75f), 48000));
    CHECK(gains(params(2, uneven, 1.0f, 0.0f, -1.0f), 48000) == gains(params(2, uneven), 48000));
}

TEST_CASE("chop: each step plays at its place on the grid, at every rate and tempo", "[fx][chop]")
{
    constexpr std::array<int, 6> four{16, 12, 16, 24, 32, 48}; // steps a loop
    constexpr std::array<int, 6> three{12, 9, 12, 18, 24, 36};
    for (const std::uint32_t bpb : {4u, 3u}) {
        for (int k = 0; k < C::rate_count; ++k) {
            const int loop = (bpb == 4 ? four : three)[static_cast<std::size_t>(k)];
            CAPTURE(bpb, C::rate_name(k));
            CHECK(C::loop_steps(k, bpb) == loop);
            // The loop is whole bars.
            const double bars = loop * C::rate_beats(k) / bpb;
            CHECK(bars == Catch::Approx(std::round(bars)));
            for (const double bpm : {60.0, 137.0, 240.0}) {
                const double frames_per_step = C::rate_beats(k) * 60.0 * rate / bpm;
                const auto total = static_cast<std::size_t>(frames_per_step * loop * 2.5);
                const auto g = gains(params(k, uneven), total, bpm, 0.0, block, bpb);
                int wrong = 0;
                for (std::size_t i = 0; i < total; ++i) {
                    const double at = static_cast<double>(i) / frames_per_step;
                    const double into = (at - std::floor(at)) * frames_per_step;
                    if (into < 26.0 || into > frames_per_step - 2.0) {
                        continue; // SMOOTH 0.5 ms: the edge
                    }
                    const int step = static_cast<int>(at) % loop;
                    wrong += g[i] == (on_at(uneven, step) ? 1.0f : 0.0f) ? 0 : 1;
                }
                CHECK(wrong == 0);
            }
        }
    }
}

TEST_CASE("chop: an edge starts on the step's first frame and takes SMOOTH", "[fx][chop]")
{
    const std::uint16_t pulse = bits("x-x-x-x-x-x-x-x-");
    // 1/16 at 120 BPM: 6000 frames a step.
    for (const float smooth : {0.5f, 5.0f, 50.0f}) {
        CAPTURE(smooth);
        const auto n = static_cast<std::size_t>(std::lround(smooth * 48.0f));
        const auto g = gains(params(2, pulse, 1.0f, smooth), 18000);
        CHECK(g[0] == 1.0f); // the first block doesn't fade in
        CHECK(g[5999] == 1.0f);
        CHECK(g[6000] < 1.0f);
        CHECK(g[6000 + n / 2 - 1] == Catch::Approx(0.5f).margin(0.07f));
        CHECK(g[6000 + n - 2] > 0.0f);
        CHECK(g[6000 + n] == 0.0f);
        CHECK(g[11999] == 0.0f);
        CHECK(g[12000] > 0.0f);
        CHECK(g[12000 + n] == 1.0f);
        // No click: never faster than the smoothstep's steepest place.
        CHECK(largest_step(g) <= 1.5f / static_cast<float>(n) + 1e-5f);
    }

    // SMOOTH longer than a step: each step still gets there, at its end, so
    // what plays doesn't depend on where playback started.
    const auto p = params(5, pulse, 1.0f, 50.0f); // 1/32T at 120: 2000 frames a step
    const auto g = gains(p, 24000);
    CHECK(g[1999] == 1.0f);
    CHECK(g[3999] == Catch::Approx(0.0f).margin(1e-5));
    CHECK(g[5999] == Catch::Approx(1.0f).margin(1e-5));
    CHECK(largest_step(g) <= 1.5f / 2000.0f + 1e-5f);
    const auto later = gains(p, 12000, 120.0, 11000.0 / 24000.0); // from the middle of a step
    const std::vector<float> a(g.begin() + 14000, g.begin() + 22000);
    const std::vector<float> b(later.begin() + 3000, later.begin() + 11000);
    CHECK(worst_difference(a, b) < 1e-3f);
}

TEST_CASE("chop: no clicks at any rate, tempo and swing, nor when they change or the grid jumps", "[fx][chop]")
{
    C e;
    e.prepare(rate, block);
    std::vector<float> all;
    double beat = 0.0;
    for (int k = 0; k < 400; ++k) {
        const double bpm = 30.0 + (k * 37) % 600;
        EffectParams p = params(k % 6, static_cast<std::uint16_t>(k * 40503 % 65536), k % 5 == 0 ? 0.3f : 1.0f, 2.0f,
                                static_cast<float>(k % 4) * 0.25f);
        p.values[C::pattern] = static_cast<float>(k % 9);
        const auto g = gains(e, p, 1000, bpm, beat, 100 + static_cast<std::uint32_t>(k % 29));
        all.insert(all.end(), g.begin(), g.end());
        beat += 1000.0 * bpm / (60.0 * rate);
        if (k % 10 == 9) {
            beat = (k * 7) % 64 + 0.4; // a jump
        }
    }
    // The gain over 2 ms (or the shortest step, 95 frames), DEPTH over 5 ms.
    CHECK(largest_step(all) < 1.5f / 95.0f + 1.0f / 240.0f);
    CHECK(largest_step(all) > 0.001f);
}

TEST_CASE("chop: DEPTH is how far an off step goes down; 0 is bit-exact", "[fx][chop]")
{
    const auto g = gains(params(2, bits("x-x-x-x-x-x-x-x-"), 0.75f), 12000);
    CHECK(g[3000] == 1.0f);
    CHECK(g[9000] == 0.25f);

    std::vector<float> l(24000);
    for (std::size_t i = 0; i < l.size(); ++i) {
        l[i] = std::sin(static_cast<float>(i) * 0.05f) * 0.7f;
    }
    const auto input = l;
    auto r = l;
    C e;
    e.prepare(rate, 24000);
    e.set_params(params(2, uneven, 0.0f));
    e.set_time(time_at(0.0, 120.0));
    e.process(l.data(), r.data(), 24000);
    CHECK(l == input);
    CHECK(r == input);
    e.reset();
    e.set_params(params(2, 0xFFFF, 1.0f)); // every step on
    e.process(l.data(), r.data(), 24000);
    CHECK(l == input);
}

TEST_CASE("chop: SWING makes every second step late, and the beats stay", "[fx][chop]")
{
    for (const double swing : {0.25, 0.5, 0.75}) {
        CAPTURE(swing);
        // Only the late steps are on: they begin late and end on time.
        const auto g = gains(params(2, bits("-x-x-x-x-x-x-x-x"), 1.0f, 0.5f, static_cast<float>(swing)), 24000);
        const auto late = static_cast<std::size_t>(6000.0 * (1.0 + swing));
        for (const std::size_t pair : {std::size_t{0}, std::size_t{12000}}) {
            CHECK(g[pair + late - 1] == 0.0f);
            CHECK(g[pair + late] > 0.0f);
            CHECK(g[pair + late + 25] == 1.0f);
            CHECK(g[pair + 11999] == 1.0f);
        }
        CHECK(g[12000] < 1.0f);
    }
    // place(): the whole loop, without gaps. A loop of 9 ends with a step of its own.
    for (const std::uint32_t bpb : {4u, 3u}) {
        for (int k = 0; k < C::rate_count; ++k) {
            const int loop = C::loop_steps(k, bpb);
            double beat = 0.0;
            for (int s = 0; s < loop; ++s) {
                const auto p = C::place(beat + 1e-7, k, bpb, 0.6);
                CAPTURE(bpb, k, s);
                CHECK(p.step == s % 16);
                CHECK(p.begin == Catch::Approx(beat).margin(1e-9));
                CHECK(p.end > p.begin);
                beat = p.end;
            }
            CHECK(beat == Catch::Approx(loop * C::rate_beats(k)));
            CHECK(C::place(-1e-3, k, bpb, 0.6).step == (loop - 1) % 16); // before the origin too
        }
    }
}

TEST_CASE("chop: the grid jumps, and the step is the one there", "[fx][chop]")
{
    C e;
    e.prepare(rate, block);
    const EffectParams p = params(2, uneven);
    for (const double beat : {0.0, 2.5, 0.25, 13.75, 2.0, 4001.25}) {
        const auto g = gains(e, p, 3000, 120.0, beat + 0.02);
        const int step = static_cast<int>(beat * 4.0) % 16;
        CAPTURE(beat);
        CHECK(e.playing_step().step == step);
        CHECK(e.playing_step().steps == uneven);
        CHECK(g[100] == (on_at(uneven, step) ? 1.0f : 0.0f));
        CHECK(largest_step(g) < 0.07f);
    }
}

TEST_CASE("chop: a copy of its state carries on as the original", "[fx][chop]")
{
    C a;
    C b;
    a.prepare(rate, block);
    b.prepare(rate, block);
    const EffectParams p = params(3, uneven, 0.8f, 9.0f, 0.3f);
    (void)gains(a, p, 4200);
    (void)gains(b, params(1, 0, 0.1f), 777);
    b.copy_state_from(a);
    const double beat = 4200.0 / 24000.0;
    CHECK(gains(a, p, 24000, 120.0, beat) == gains(b, p, 24000, 120.0, beat));
}

TEST_CASE("chop: in an engine it plays the same at any block size", "[fx][chop][engine]")
{
    // SWING and a triplet rate, through tempo changes on beats inside a
    // block, a meter change on a bar line, PLAY and STOP.
    const std::vector<At> commands{
        {30000, Command::make_set_tempo(171.0)},                          // from beat 2 (frame 48000)
        {50000, Command::make_set_beats_per_bar(3)},                      // from beat 4
        {70000, Command::make_transport(TransportAction::start)}, // from the next bar line
        {160000, Command::make_set_tempo(93.0)},
        {200000, Command::make_transport(TransportAction::stop)},
    };
    for (const int k : {0, 2, 3}) {
        CAPTURE(C::rate_name(k));
        const EffectParams p = params(k, uneven, 1.0f, 4.0f, 0.2f);
        const auto whole = engine_gains(p, 240000, 512, commands);
        CHECK(worst_difference(whole, engine_gains(p, 240000, 128, commands)) < 2e-4f);
        CHECK(worst_difference(whole, engine_gains(p, 240000, 77, commands)) < 2e-4f);
        CHECK(largest_step({whole.begin() + 100, whole.end()}) < 1.5f / 192.0f + 1e-3f);
    }
}

TEST_CASE("chop: the steps follow a tempo change from its beat, and a new meter from its bar line",
          "[fx][chop][engine]")
{
    const std::vector<At> commands{
        {30000, Command::make_set_tempo(240.0)},     // from beat 2 (frame 48000): 12000 frames a beat
        {50000, Command::make_set_beats_per_bar(3)}, // from beat 4 (frame 72000)
    };
    const auto g = engine_gains(params(2, uneven), 72000 + 3 * 36000, 512, commands);
    int wrong = 0;
    const auto check = [&](std::size_t from, std::size_t step_frames, int step) {
        for (std::size_t i = from + 26; i < from + step_frames; ++i) {
            wrong += std::fabs(g[i] - (on_at(uneven, step) ? 1.0f : 0.0f)) < 1e-4f ? 0 : 1;
        }
    };
    for (int s = 0; s < 8; ++s) { // beats 0 and 1 at 120
        check(static_cast<std::size_t>(s) * 6000, 6000, s);
    }
    for (int s = 0; s < 8; ++s) { // beats 2 and 3 at 240
        check(48000 + static_cast<std::size_t>(s) * 3000, 3000, 8 + s);
    }
    for (int s = 0; s < 36; ++s) { // three bars of 3/4: 12 steps each
        check(72000 + static_cast<std::size_t>(s) * 3000, 3000, s % 12);
    }
    CHECK(wrong == 0);
}

TEST_CASE("chop: PLAY starts the pattern on its bar line, and STOP lets it run on", "[fx][chop][engine]")
{
    // 1/8: the pattern is two bars (of 96000 frames). Stopped, it runs from
    // the grid's start; PLAY in the first bar starts the transport on the
    // second one's line, in the middle of the pattern.
    const std::size_t step = 12000;
    const std::vector<At> commands{
        {20000, Command::make_transport(TransportAction::start)},
        {96000 + 5 * 12000 + 1234, Command::make_transport(TransportAction::stop)},
    };
    const auto g = engine_gains(params(0, uneven), 96000 + 16 * 12000, 512, commands);
    int wrong = 0;
    for (std::size_t s = 0; s < 24; ++s) {
        const int expected = static_cast<int>(s < 8 ? s : s - 8);
        for (std::size_t i = s * step + 26; i < (s + 1) * step; ++i) {
            wrong += std::fabs(g[i] - (on_at(uneven, expected) ? 1.0f : 0.0f)) < 1e-4f ? 0 : 1;
        }
    }
    CHECK(wrong == 0);
}

TEST_CASE("chop: EXPORT chops as playing live does", "[fx][chop][engine][export]")
{
    struct Sink final : ExportSink {
        bool begin(const ExportStart&) override { return true; }
        bool write(const ExportBlock& b) override
        {
            left.insert(left.end(), b.master.left, b.master.left + b.frames);
            return true;
        }
        std::vector<float> left;
    };
    Engine engine(manual_config());
    engine.set_master_limit_on(false);
    engine.prepare(rate, 256);
    publish_dc(engine, 0, 0.5f, 480000);
    ClipContents held;
    held.beats = 8;
    ClipNote n;
    n.pitch = 60;
    n.start = 0;
    n.length = 8 * 960;
    n.velocity = 100;
    held.notes.push_back(n);
    SceneContents scene;
    scene.slots = {engine.clip_store().create(held)};
    scene.beats = 8;
    const SceneId id = engine.create_scene(scene);
    REQUIRE(engine.append_chain_step(id, 0, 1));
    ExportSettings s;
    s.range = ExportRange::song();
    s.tail = ExportTail::off();
    s.sample_rate = rate;
    s.pitch_range_semitones = 0;
    const auto exported = [&] {
        SetState set = engine.capture_set();
        set.transport.tempo_bpm = 120.0;
        Sink sink;
        ExportRender exporter(set, s);
        REQUIRE(exporter.run(sink).status == ExportStatus::done);
        return sink.left;
    };
    const auto plain = exported();
    const EffectParams p = params(0, uneven, 1.0f, 3.0f, 0.4f); // 2 bars
    set_chop(engine, 0, 0, p);
    const auto chopped = exported();
    REQUIRE(chopped.size() == 192000);
    REQUIRE(plain.size() == 192000);

    // Live, started on the grid's second bar.
    const auto live = engine_gains(p, 96000 + 192000, 512, {{20000, Command::make_transport(TransportAction::start)}});
    float worst = 0.0f;
    float quietest = 1.0f;
    for (std::size_t i = 64; i + 64 < chopped.size(); ++i) {
        quietest = std::min(quietest, std::fabs(plain[i]));
        worst = std::max(worst, std::fabs(chopped[i] / plain[i] - live[96000 + i]));
    }
    CHECK(quietest > 0.01f);
    CHECK(worst < 1e-3f);
}

TEST_CASE("chop: the read-out is the playing step, on a silent track too, and none when OFF", "[fx][chop][engine]")
{
    Engine engine(manual_config());
    engine.prepare(rate, block);
    CHECK(engine.track_fx_step(0, 2).step == -1);
    set_chop(engine, 0, 2, params(2, uneven));
    REQUIRE(engine.set_track_fx(0, 3, EffectType::tremolo));
    std::vector<float> l(block);
    std::vector<float> r(block);
    const auto run = [&](int blocks) {
        for (int b = 0; b < blocks; ++b) {
            render(engine, l.data(), r.data(), block);
        }
    };
    for (int b = 1; b <= 1500; ++b) {
        run(1);
        REQUIRE(engine.track_fx_step(0, 2).step == (b * 128 - 1) / 6000 % 16);
    }
    CHECK(engine.track_fx_step(0, 2).steps == uneven);
    CHECK(engine.track_fx_step(0, 3).step == -1);
    CHECK(engine.track_fx_step(0, 99).step == -1);
    CHECK(engine.track_fx_step(999, 0).step == -1);

    // A preset, then an edit of it: the steps first, then USER.
    REQUIRE(engine.set_track_fx_param(0, 2, C::pattern, 6.0f));
    run(1);
    CHECK(engine.track_fx_step(0, 2).steps == C::preset_steps(6));
    const auto edited = static_cast<std::uint16_t>(C::preset_steps(6) ^ 2u);
    REQUIRE(engine.set_track_fx_param(0, 2, C::steps, static_cast<float>(edited)));
    run(1);
    CHECK(engine.track_fx_step(0, 2).steps == C::preset_steps(6));
    REQUIRE(engine.set_track_fx_param(0, 2, C::pattern, 0.0f));
    run(1);
    CHECK(engine.track_fx_step(0, 2).steps == edited);

    REQUIRE(engine.move_track_fx(0, 2, -1));
    run(40);
    CHECK(engine.track_fx_step(0, 1).step >= 0);
    CHECK(engine.track_fx_step(0, 2).step == -1);
    REQUIRE(engine.set_track_fx_on(0, 1, false));
    run(40);
    CHECK(engine.track_fx_step(0, 1).step == -1);
    REQUIRE(engine.set_track_fx_on(0, 1, true));
    run(1);
    CHECK(engine.track_fx_step(0, 1).step >= 0);
    REQUIRE(engine.remove_track_fx(0, 1));
    REQUIRE(engine.remove_track_fx(0, 3)); // the chain empty
    run(40);
    CHECK(engine.track_fx_step(0, 1).step == -1);
}

TEST_CASE("chop: a note after silence starts at the step's gain", "[fx][chop][engine]")
{
    // Step 1 is on and step 2 off, 50 ms edges: a note in the middle of either
    // has the step's gain from its first frame.
    const float level = played(nullptr, 4800, 128)[4000];
    for (const bool on : {true, false}) {
        CAPTURE(on);
        Engine engine(manual_config());
        engine.set_master_limit_on(false);
        engine.prepare(rate, block);
        publish_dc(engine, 0, 0.5f, 48000);
        set_chop(engine, 0, 0, params(2, bits("x-x-x-x-x-x-x-x-"), 1.0f, 50.0f));
        std::vector<float> l(block);
        std::vector<float> r(block);
        for (int b = 0; b < (on ? 775 : 820); ++b) { // frame 99200, 3200 into a step; 104960, 2960 into the next
            render(engine, l.data(), r.data(), block);
        }
        REQUIRE(engine.push_command(Command::make_note_on(60, 1.0f, 0, 0)));
        render(engine, l.data(), r.data(), block);
        CHECK(l[block - 1] == Catch::Approx(on ? level : 0.0f).margin(1e-4));
    }
}

TEST_CASE("chop: RATE, PATTERN and DEPTH are modulatable in a chain", "[fx][chop][modulation]")
{
    const auto run = [&](std::size_t param, float sum, const EffectParams& p) {
        FxChain chain;
        FxScratch scratch;
        scratch.prepare(512);
        chain.prepare(rate, 512, 0);
        REQUIRE(chain.set(0, EffectType::chop));
        for (std::size_t i = 0; i < effect_param_count; ++i) {
            REQUIRE(chain.set_param(0, i, p.values[i]));
        }
        std::array<float, fx_mod_size> sums{};
        sums[param] = sum;
        std::vector<float> l(48000, 1.0f);
        std::vector<float> r(48000, 1.0f);
        for (std::size_t at = 0; at < l.size(); at += 32) {
            (void)chain.process(l.data() + at, r.data() + at, 32, true, scratch,
                                time_at(static_cast<double>(at) / 24000.0, 120.0), sums.data());
        }
        return l;
    };
    const EffectParams p = params(2, uneven);
    EffectParams q = p;
    q.values[C::rate] = 4.0f; // two of five choices up
    CHECK(run(C::rate, 0.4f, p) == run(C::rate, 0.0f, q));
    CHECK(run(C::rate, 0.4f, p) != run(C::rate, 0.0f, p));
    q = p;
    q.values[C::pattern] = 4.0f;
    CHECK(run(C::pattern, 0.5f, p) == run(C::pattern, 0.0f, q));
    CHECK(run(C::pattern, 0.02f, p) == run(C::pattern, 0.0f, p)); // rounded: not enough to leave USER
    CHECK(run(C::depth, -0.5f, p)[6000 * 5 + 3000] == Catch::Approx(0.5f));
    CHECK(run(C::steps, 0.5f, p) == run(C::steps, 0.0f, p));
}

TEST_CASE("chop: duplicating the slot or the track keeps its settings and steps", "[fx][chop][engine]")
{
    Engine engine(manual_config());
    engine.prepare(rate, block);
    publish_dc(engine, 0, 0.1f, 4800);
    const EffectParams p = params(3, uneven, 0.6f, 12.0f, 0.33f);
    set_chop(engine, 0, 0, p);
    REQUIRE(engine.duplicate_track_fx(0, 0));
    CHECK(engine.track_fx(0).slots[1].type == EffectType::chop);
    CHECK(engine.track_fx(0).slots[1].params.values == p.values);
    REQUIRE(engine.duplicate_track(0, 7).ok);
    CHECK(engine.track_fx(7).slots[0].type == EffectType::chop);
    CHECK(engine.track_fx(7).slots[0].params.values == p.values);
}

TEST_CASE("chop: editing and moving in every slot doesn't allocate or lock on the audio thread",
          "[fx][chop][engine][realtime][rt-guard]")
{
    if constexpr (audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        EngineConfig config = manual_config();
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        engine.prepare(rate, 512);
        for (std::size_t t = 0; t < engine.track_count(); ++t) {
            publish_dc(engine, t, 0.2f, 4800);
            for (std::size_t s = 0; s < fx_slot_count; ++s) {
                set_chop(engine, t, s, params(static_cast<int>((t + s) % 6), uneven));
            }
        }
        REQUIRE(engine.set_modulator(0, default_modulator_settings(ModType::lfo)) == ModResult::ok);
        ModAssignment a; // that chain runs sub-block by sub-block
        a.modulator = 0;
        a.target = track_fx_address(1, 1, C::pattern);
        a.from = -0.5f;
        a.to = 0.5f;
        REQUIRE(engine.assign_modulation(a) == ModResult::ok);
        std::vector<float> l(512);
        std::vector<float> r(512);
        REQUIRE(engine.push_command(Command::make_transport(TransportAction::start)));
        for (int round = 0; round < 60; ++round) {
            REQUIRE(engine.push_command(Command::make_set_tempo(round % 2 == 0 ? 999.0 : 90.0)));
            REQUIRE(engine.push_command(Command::make_set_beats_per_bar(round % 3 == 0 ? 3 : 4)));
            for (std::size_t t = 0; t < engine.track_count(); ++t) {
                const auto k = static_cast<std::size_t>(round * 5) + t * 3;
                (void)engine.set_track_fx_param(t, k % fx_slot_count, C::steps, static_cast<float>(k * 977 % 65536));
                (void)engine.set_track_fx_param(t, k % fx_slot_count, C::pattern, static_cast<float>(k % 9));
                (void)engine.set_track_fx_on(t, (k + 2) % fx_slot_count, k % 5 != 0);
                if (k % 7 == 0) {
                    (void)engine.move_track_fx(t, k % 3, 1);
                }
                if (k % 11 == 0) {
                    REQUIRE(engine.push_command(Command::make_note_on(60, 1.0f, 17, static_cast<std::uint8_t>(t))));
                }
            }
            for (int b = 0; b < 3; ++b) {
                render(engine, l.data(), r.data(), 512);
            }
        }
        CHECK(log.total() == 0);
    } else {
        SUCCEED("guard compiled out in release builds");
    }
}
