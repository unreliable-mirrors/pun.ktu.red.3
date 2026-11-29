// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// AUTOPAN (issue #214, ADR 0244): an LFO moves the sound from side to side,
// synced to the bar grid (4 BARS to 1/32, straight, triplet or dotted) or
// FREE (0.05 to 20 Hz), with Depth, six shapes (RANDOM among them), Phase
// and Mix; the stereo image rotates, and a mono source keeps its loudness.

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
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

using pun::engine::AutopanEffect;
using pun::engine::Command;
using pun::engine::EffectParams;
using pun::engine::EffectType;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::Event;

namespace {

using A = AutopanEffect;

constexpr double rate = 48000.0;
constexpr std::uint32_t block = 128;
constexpr double beats_per_frame = 2.0 / rate; // 120 BPM
constexpr float max_step = 2.0f / 96.0f;       // the slew limit: a full swing (2) per 2 ms at 48 kHz
constexpr double pi = 3.14159265358979323846;

EffectParams params(int division, int feel, float depth, int shape, float phase = 0.0f)
{
    EffectParams p = pun::engine::default_effect_params(EffectType::autopan);
    p.values[A::division] = static_cast<float>(division);
    p.values[A::feel] = static_cast<float>(feel);
    p.values[A::depth] = depth;
    p.values[A::shape] = static_cast<float>(shape);
    p.values[A::phase] = phase;
    return p;
}

EffectParams free_params(float hz, float depth, int shape)
{
    EffectParams p = params(A::default_division, 0, depth, shape);
    p.values[A::rate_mode] = 1.0f;
    p.values[A::free_hz] = hz;
    return p;
}

// The position after every frame, one frame per call (the grid at 120 BPM
// from `beat`).
std::vector<float> positions(A& e, std::size_t frames, double& beat)
{
    std::vector<float> out;
    out.reserve(frames);
    for (std::size_t i = 0; i < frames; ++i) {
        float l = 0.5f;
        float r = 0.5f;
        e.set_time({beat, beats_per_frame});
        e.process(&l, &r, 1);
        out.push_back(e.position());
        beat += beats_per_frame;
    }
    return out;
}

struct Out {
    std::vector<float> left;
    std::vector<float> right;
};

// Runs `e` in blocks on a DC of `l` / `r`.
Out run(A& e, std::size_t blocks, double& beat, float l_in, float r_in)
{
    Out o;
    for (std::size_t b = 0; b < blocks; ++b) {
        std::vector<float> l(block, l_in);
        std::vector<float> r(block, r_in);
        e.set_time({beat, beats_per_frame});
        e.process(l.data(), r.data(), block);
        o.left.insert(o.left.end(), l.begin(), l.end());
        o.right.insert(o.right.end(), r.begin(), r.end());
        beat += beats_per_frame * block;
    }
    return o;
}

float max_jump(const std::vector<float>& s)
{
    float m = 0.0f;
    for (std::size_t i = 1; i < s.size(); ++i) {
        m = std::max(m, std::fabs(s[i] - s[i - 1]));
    }
    return m;
}

std::unique_ptr<A> autopan(const EffectParams& p, std::uint64_t seed = 1)
{
    auto e = std::make_unique<A>();
    e->seed(seed);
    e->prepare(rate, block);
    e->set_params(p);
    return e;
}

// The ADR's rotation, straight from its words: the left input at p - w,
// the right at p + w (w = 1 - |p|), each equal-power, summed, times the
// gain that keeps a mono source's power.
std::array<double, 4> reference_matrix(double p)
{
    const double w = 1.0 - std::fabs(p);
    const auto pan = [](double x, double& gl, double& gr) {
        const double theta = (x + 1.0) * pi / 4.0;
        gl = std::cos(theta);
        gr = std::sin(theta);
    };
    double ll = 0.0;
    double lr = 0.0;
    double rl = 0.0;
    double rr = 0.0;
    pan(p - w, ll, lr); // the left input: to L by ll, to R by lr
    pan(p + w, rl, rr);
    const double mono = (ll + rl) * (ll + rl) + (lr + rr) * (lr + rr);
    const double g = std::sqrt(2.0 / mono);
    return {g * ll, g * rl, g * lr, g * rr};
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

// One block; returns the grid's beat at its first frame.
double render(Engine& engine, std::vector<float>& left, std::vector<float>& right)
{
    left.assign(block, 0.0f);
    right.assign(block, 0.0f);
    float* outputs[] = {left.data(), right.data()};
    engine.render(outputs, 2, block);
    Event e{};
    while (engine.pop_event(e)) {
    }
    return engine.grid_beat_position();
}

double db(double ratio)
{
    return 10.0 * std::log10(ratio);
}

} // namespace

TEST_CASE("autopan: type, parameters, divisions and shapes", "[fx][autopan]")
{
    CHECK(pun::engine::valid_effect_type(EffectType::autopan));
    CHECK(static_cast<int>(EffectType::autopan) == 7);
    CHECK(std::string(pun::engine::effect_type_name(EffectType::autopan)) == "AUTOPAN");
    CHECK(pun::engine::make_effect(EffectType::autopan) != nullptr);
    CHECK(A{}.tail_frames() == 0);

    const auto d = pun::engine::default_effect_params(EffectType::autopan).values;
    CHECK(d[A::rate_mode] == 0.0f);
    CHECK(d[A::division] == 3.0f); // 1/2
    CHECK(d[A::feel] == 0.0f);
    CHECK(d[A::free_hz] == 0.5f);
    CHECK(d[A::depth] == 0.5f);
    CHECK(d[A::shape] == 0.0f);
    CHECK(d[A::phase] == 0.0f);
    CHECK(d[A::on_scene_launch] == 1.0f);

    // Cycles in beats: a bar is 4.
    const double straight[] = {16.0, 8.0, 4.0, 2.0, 1.0, 0.5, 0.25, 0.125};
    for (int i = 0; i < A::division_count; ++i) {
        CAPTURE(i);
        CHECK(A::cycle_beats(i, 0) == straight[i]);
        CHECK(A::cycle_beats(i, 1) == Catch::Approx(straight[i] * 2.0 / 3.0));
        CHECK(A::cycle_beats(i, 2) == straight[i] * 1.5);
    }
    CHECK(std::string(A::division_name(0, 0)) == "4 BARS");
    CHECK(std::string(A::division_name(2, 1)) == "1 BAR T");
    CHECK(std::string(A::division_name(6, 2)) == "1/16D");
    CHECK(std::string(A::division_name(8, 0)) == "?");

    // Shapes at cycle position 0: SINE and TRIANGLE centred heading right,
    // SQUARE right, SAW UP left, SAW DOWN right.
    CHECK(A::shape_value(A::sine, 0.0) == 0.0f);
    CHECK(A::shape_value(A::sine, 0.01) > 0.0f);
    CHECK(A::shape_value(A::sine, 0.25) == 1.0f);
    CHECK(A::shape_value(A::sine, 0.75) == -1.0f);
    CHECK(A::shape_value(A::triangle, 0.0) == 0.0f);
    CHECK(A::shape_value(A::triangle, 0.125) == 0.5f);
    CHECK(A::shape_value(A::triangle, 0.25) == 1.0f);
    CHECK(A::shape_value(A::triangle, 0.5) == 0.0f);
    CHECK(A::shape_value(A::triangle, 0.75) == -1.0f);
    CHECK(A::shape_value(A::square, 0.0) == 1.0f);
    CHECK(A::shape_value(A::square, 0.6) == -1.0f);
    CHECK(A::shape_value(A::saw_up, 0.0) == -1.0f);
    CHECK(A::shape_value(A::saw_up, 0.75) == 0.5f);
    CHECK(A::shape_value(A::saw_down, 0.0) == 1.0f);
    CHECK(A::shape_value(A::saw_down, 0.75) == -0.5f);
    CHECK(A::shape_value(A::triangle, 3.125) == A::shape_value(A::triangle, 0.125)); // wraps

    // RANDOM: uniform in -1..1, a raised cosine between the cycles' targets.
    double sum = 0.0;
    float lo = 1.0f;
    float hi = -1.0f;
    for (std::int64_t n = -500; n < 9500; ++n) {
        const float t = A::random_target(42, n);
        REQUIRE(t >= -1.0f);
        REQUIRE(t < 1.0f);
        sum += t;
        lo = std::min(lo, t);
        hi = std::max(hi, t);
    }
    CHECK(sum / 10000.0 == Catch::Approx(0.0).margin(0.03));
    CHECK(lo < -0.99f);
    CHECK(hi > 0.99f);
    CHECK(A::random_target(42, 3) != A::random_target(43, 3));
    CHECK(A::random_position(42, 5.0) == A::random_target(42, 4));
    CHECK(A::random_position(42, 5.5) == Catch::Approx(0.5f * (A::random_target(42, 4) + A::random_target(42, 5))));
    CHECK(A::random_position(42, 5.999999) == Catch::Approx(A::random_target(42, 5)).margin(1e-5));

    // Modulation (ADR 0143): FREE Hz (log), DEPTH and PHASE; the choices not.
    const auto* hz = pun::engine::effect_mod_spec(EffectType::autopan, A::free_hz);
    REQUIRE(hz != nullptr);
    CHECK(hz->min == 0.05f);
    CHECK(hz->max == 20.0f);
    CHECK(hz->curve == pun::engine::ModCurve::log);
    const auto* depth = pun::engine::effect_mod_spec(EffectType::autopan, A::depth);
    REQUIRE(depth != nullptr);
    CHECK(depth->min == 0.0f);
    CHECK(depth->max == 1.0f);
    const auto* phase = pun::engine::effect_mod_spec(EffectType::autopan, A::phase);
    REQUIRE(phase != nullptr);
    CHECK(phase->max == 360.0f);
    CHECK(phase->curve == pun::engine::ModCurve::linear);
    for (const std::size_t i : {A::rate_mode, A::division, A::feel, A::shape, A::on_scene_launch}) {
        CHECK(pun::engine::effect_mod_spec(EffectType::autopan, i) == nullptr);
    }
}

TEST_CASE("autopan: the rotation is the ADR's, and a mono source keeps its power", "[fx][autopan]")
{
    const auto centre = A::pan_matrix(0.0f);
    CHECK(centre == std::array<float, 4>{1.0f, 0.0f, 0.0f, 1.0f});
    for (int k = -100; k <= 100; ++k) {
        const float p = static_cast<float>(k) / 100.0f;
        CAPTURE(p);
        const auto m = A::pan_matrix(p);
        const auto ref = reference_matrix(static_cast<double>(p));
        for (int j = 0; j < 4; ++j) {
            CAPTURE(j);
            REQUIRE(m[static_cast<std::size_t>(j)] == Catch::Approx(ref[static_cast<std::size_t>(j)]).margin(2e-6));
        }
        const double l = static_cast<double>(m[0]) + m[1];
        const double r = static_cast<double>(m[2]) + m[3];
        REQUIRE(db((l * l + r * r) / 2.0) == Catch::Approx(0.0).margin(1e-4));
    }
    // At the ends both inputs sit on one side.
    CHECK(A::pan_matrix(1.0f)[0] == 0.0f);
    CHECK(A::pan_matrix(1.0f)[1] == 0.0f);
    CHECK(A::pan_matrix(-1.0f)[2] == 0.0f);
    CHECK(A::pan_matrix(-1.0f)[3] == 0.0f);
    CHECK(A::pan_matrix(2.0f) == A::pan_matrix(1.0f)); // clamped
}

TEST_CASE("autopan: depth 0 is bit-exact pass-through", "[fx][autopan]")
{
    for (int shape = 0; shape < A::shape_count; ++shape) {
        CAPTURE(shape);
        auto e = autopan(params(7, 1, 0.0f, shape, 90.0f));
        double beat = 0.3;
        for (int b = 0; b < 20; ++b) {
            std::vector<float> l(block);
            std::vector<float> r(block);
            for (std::uint32_t i = 0; i < block; ++i) {
                l[i] = std::sin(0.01f * static_cast<float>(i + b * block));
                r[i] = -0.3f + 1e-30f * static_cast<float>(i);
            }
            const auto l0 = l;
            const auto r0 = r;
            e->set_time({beat, beats_per_frame});
            e->process(l.data(), r.data(), block);
            REQUIRE(l == l0);
            REQUIRE(r == r0);
            beat += beats_per_frame * block;
        }
    }

    // Back to 0 from a depth: once the position has slewed back, bit-exact again.
    auto e = autopan(params(4, 0, 1.0f, A::square));
    double beat = 0.0;
    (void)run(*e, 10, beat, 0.5f, 0.5f);
    CHECK(e->position() == 1.0f);
    e->set_params(params(4, 0, 0.0f, A::square));
    (void)run(*e, 2, beat, 0.5f, 0.5f);
    CHECK(e->position() == 0.0f);
    std::vector<float> l(block, 0.7f);
    std::vector<float> r(block, -0.2f);
    e->set_time({beat, beats_per_frame});
    e->process(l.data(), r.data(), block);
    CHECK(l == std::vector<float>(block, 0.7f));
    CHECK(r == std::vector<float>(block, -0.2f));
}

TEST_CASE("autopan: synced, the position follows the shape locked to the bar, shifted by PHASE", "[fx][autopan]")
{
    struct Case {
        int division;
        int feel;
        int shape;
        float depth;
        float phase;
    };
    // SINE and TRIANGLE are below the slew limit: they follow exactly.
    const Case cases[] = {
        {4, 0, A::sine, 1.0f, 0.0f},       // 1/4: one cycle per beat
        {5, 1, A::sine, 0.6f, 90.0f},      // 1/8T
        {3, 2, A::triangle, 1.0f, 0.0f},   // 1/2D
        {6, 0, A::triangle, 0.5f, 270.0f}, // 1/16
        {7, 0, A::sine, 1.0f, 45.0f},      // 1/32
        {0, 0, A::sine, 1.0f, 0.0f},       // 4 BARS
        {2, 1, A::triangle, 0.8f, 180.0f}, // 1 BAR T
    };
    for (const auto& c : cases) {
        CAPTURE(c.division, c.feel, c.shape, c.depth, c.phase);
        auto e = autopan(params(c.division, c.feel, c.depth, c.shape, c.phase));
        const double start = 7.3; // anywhere on the grid
        double beat = start;
        const auto pos = positions(*e, 30000, beat);
        const double cycle = A::cycle_beats(c.division, c.feel);
        for (std::size_t i = 0; i < pos.size(); i += 7) {
            const double b = start + beats_per_frame * static_cast<double>(i);
            const float expected = c.depth * A::shape_value(c.shape, b / cycle + c.phase / 360.0);
            CAPTURE(i);
            REQUIRE(pos[i] == Catch::Approx(expected).margin(1e-5));
        }
    }

    // On the bar line, 1 BAR SINE is centred, a quarter bar later hard right.
    auto e = autopan(params(2, 0, 1.0f, A::sine));
    double beat = 8.0;
    const auto pos = positions(*e, 24001, beat); // one beat at 120 BPM
    CHECK(pos[0] == Catch::Approx(0.0f).margin(1e-6));
    CHECK(pos[24000] == Catch::Approx(1.0f).margin(1e-6));

    // PHASE 0 and 180 move opposite.
    auto a = autopan(params(4, 0, 0.9f, A::sine, 0.0f));
    auto b = autopan(params(4, 0, 0.9f, A::sine, 180.0f));
    double ba = 3.0;
    double bb = 3.0;
    const auto pa = positions(*a, 20000, ba);
    const auto pb = positions(*b, 20000, bb);
    for (std::size_t i = 0; i < pa.size(); i += 13) {
        REQUIRE(pa[i] == Catch::Approx(-pb[i]).margin(1e-5));
    }
}

TEST_CASE("autopan: the output is the rotation at the position", "[fx][autopan]")
{
    // In blocks: every frame's output is pan_matrix(position) of its input.
    for (const int shape : {static_cast<int>(A::sine), static_cast<int>(A::random)}) {
        CAPTURE(shape);
        auto e = autopan(params(5, 0, 1.0f, shape), 11);
        auto f = autopan(params(5, 0, 1.0f, shape), 11);
        double beat = 1.1;
        double beat_f = 1.1;
        const Out o = run(*e, 100, beat, 0.6f, 0.25f);
        const auto pos = positions(*f, 100 * block, beat_f);
        for (std::size_t i = 0; i < pos.size(); ++i) {
            const auto m = A::pan_matrix(pos[i]);
            CAPTURE(i);
            REQUIRE(o.left[i] == Catch::Approx(m[0] * 0.6f + m[1] * 0.25f).margin(1e-5));
            REQUIRE(o.right[i] == Catch::Approx(m[2] * 0.6f + m[3] * 0.25f).margin(1e-5));
        }
    }
}

TEST_CASE("autopan: FREE runs at its rate in Hz, clamped to 0.05..20", "[fx][autopan]")
{
    auto e = autopan(free_params(3.0f, 1.0f, A::sine));
    double beat = 123.4; // the grid has no say
    const auto pos = positions(*e, 40000, beat);
    for (std::size_t i = 0; i < pos.size(); i += 53) {
        const double phase = 3.0 * static_cast<double>(i) / rate;
        REQUIRE(pos[i] == Catch::Approx(std::sin(2.0 * pi * phase)).margin(1e-4));
    }

    // Clamped: 100 Hz runs at 20, 0 at 0.05.
    e->set_params(free_params(100.0f, 1.0f, A::sine));
    e->reset();
    (void)run(*e, 3, beat, 0.5f, 0.5f);
    CHECK(e->free_position() == Catch::Approx(20.0 * 3 * block / rate));
    e->set_params(free_params(0.0f, 1.0f, A::sine));
    e->reset();
    (void)run(*e, 3, beat, 0.5f, 0.5f);
    CHECK(e->free_position() == Catch::Approx(0.05 * 3 * block / rate));

    // restart() sets it to 0.
    e->restart();
    CHECK(e->free_position() == 0.0);
}

TEST_CASE("autopan: each shape's positions", "[fx][autopan]")
{
    // 1/4 at 120 BPM: 24000 frames a cycle. The SAWs' ramps and RANDOM's
    // glides are well below the slew limit; the edges take up to 96 frames.
    for (int shape = 0; shape < A::shape_count; ++shape) {
        for (const float depth : {1.0f, 0.4f}) {
            CAPTURE(shape, depth);
            auto e = autopan(params(4, 0, depth, shape), 77);
            double beat = 0.0;
            const auto pos = positions(*e, 3 * 24000, beat);
            for (std::size_t i = 0; i < pos.size(); i += 11) {
                const std::size_t in_cycle = i % 24000;
                // Just after an edge the slew limit is still catching up (the
                // very first frame jumps straight to the shape).
                const bool wrap_edge = i >= 24000 && in_cycle < 100;
                const bool mid_edge = in_cycle >= 12000 && in_cycle < 12100;
                const bool after_edge = (shape == A::square && (wrap_edge || mid_edge))
                                        || ((shape == A::saw_up || shape == A::saw_down) && wrap_edge);
                if (after_edge) {
                    continue;
                }
                const double phase = static_cast<double>(i) / 24000.0;
                const float shaped = shape == A::random ? A::random_position(77, phase) : A::shape_value(shape, phase);
                CAPTURE(i);
                REQUIRE(pos[i] == Catch::Approx(depth * shaped).margin(1e-5));
            }
        }
    }
    // SQUARE's plateaus are exact.
    auto e = autopan(params(4, 0, 0.75f, A::square));
    double beat = 0.0;
    const auto pos = positions(*e, 48000, beat);
    CHECK(pos[6000] == 0.75f);
    CHECK(pos[18000] == -0.75f);
    CHECK(pos[30000] == 0.75f);
}

TEST_CASE("autopan: the position is slew-limited, no steps", "[fx][autopan]")
{
    for (const int shape : {static_cast<int>(A::square), static_cast<int>(A::saw_up), static_cast<int>(A::saw_down),
                            static_cast<int>(A::random)}) {
        CAPTURE(shape);
        auto e = autopan(params(7, 1, 1.0f, shape)); // 1/32T: the fastest synced rate
        double beat = 0.0;
        const auto pos = positions(*e, 20000, beat);
        CHECK(max_jump(pos) <= max_step * 1.0001f);
        if (shape != A::random) {
            const auto [lo, hi] = std::minmax_element(pos.begin(), pos.end());
            CHECK(*lo < -0.6f); // still swinging
            CHECK(*hi > 0.6f);
        }
    }

    // Changes of rate, shape, depth, phase and a restart jump nowhere either.
    auto f = autopan(params(4, 0, 1.0f, A::sine));
    double beat = 0.1;
    auto all = positions(*f, 4000, beat);
    const EffectParams changes[] = {params(6, 2, 1.0f, A::sine), params(6, 2, 1.0f, A::square, 180.0f),
                                    params(3, 1, 0.2f, A::saw_up), params(7, 0, 1.0f, A::random),
                                    params(0, 0, 1.0f, A::saw_down, 90.0f)};
    for (const auto& p : changes) {
        f->set_params(p);
        const auto part = positions(*f, 4000, beat);
        all.insert(all.end(), part.begin(), part.end());
        f->set_time({beat, beats_per_frame});
        f->restart();
        const auto after = positions(*f, 1000, beat);
        all.insert(all.end(), after.begin(), after.end());
    }
    CHECK(max_jump(all) <= max_step * 1.0001f);

    // And the output follows: no jump bigger than the rotation allows.
    auto g = autopan(params(7, 0, 1.0f, A::square));
    beat = 0.0;
    const Out o = run(*g, 200, beat, 0.5f, 0.5f);
    CHECK(max_jump(o.left) < 0.02f);
    CHECK(max_jump(o.right) < 0.02f);
}

TEST_CASE("autopan: RANDOM is deterministic, seeded per slot, and restarts its sequence", "[fx][autopan]")
{
    const auto render_with = [](A& e, double start) {
        double beat = start;
        Out o = run(e, 300, beat, 0.4f, -0.3f);
        o.left.insert(o.left.end(), o.right.begin(), o.right.end());
        return o.left;
    };
    const EffectParams p = params(6, 0, 1.0f, A::random); // 1/16
    auto a = autopan(p, 7);
    auto b = autopan(p, 7);
    auto c = autopan(p, 8);
    const auto first = render_with(*a, 0.0);
    CHECK(first == render_with(*b, 0.0));
    CHECK(first != render_with(*c, 0.0));
    a->reset(); // starts afresh: the same sequence again
    CHECK(render_with(*a, 0.0) == first);

    // A restart starts the sequence again from the block it lands in: after
    // the slew limit has caught up, as a fresh one from the grid's origin.
    auto d = autopan(p, 7);
    double beat = 0.0;
    (void)positions(*d, 7777, beat);
    d->set_time({beat, beats_per_frame});
    d->restart();
    CHECK(d->anchor_beat() == beat);
    const auto restarted = positions(*d, 20000, beat);
    auto fresh = autopan(p, 7);
    double origin = 0.0;
    const auto from_origin = positions(*fresh, 20000, origin);
    for (std::size_t i = 200; i < restarted.size(); ++i) {
        REQUIRE(restarted[i] == Catch::Approx(from_origin[i]).margin(1e-5));
    }

    // FREE RANDOM: the same, counted from its start.
    auto fa = autopan(free_params(7.0f, 1.0f, A::random), 3);
    auto fb = autopan(free_params(7.0f, 1.0f, A::random), 3);
    double x = 0.0;
    double y = 50.0;
    CHECK(positions(*fa, 20000, x) == positions(*fb, 20000, y));
    fa->restart();
    fb->restart();
    CHECK(fa->free_position() == 0.0);
    CHECK(positions(*fa, 10000, x) == positions(*fb, 10000, y));
    fa->reset(); // as a fresh one
    auto fc = autopan(free_params(7.0f, 1.0f, A::random), 3);
    CHECK(positions(*fa, 10000, x) == positions(*fc, 10000, y));

    // The chain seeds each unit from its seed (the track) and the slot.
    pun::engine::FxChain t0(16, 0);
    pun::engine::FxChain t0_again(16, 0);
    pun::engine::FxChain t1(16, 1);
    for (auto* chain : {&t0, &t0_again, &t1}) {
        chain->prepare(rate, block, 960);
        REQUIRE(chain->set(0, EffectType::autopan));
        REQUIRE(chain->set(1, EffectType::autopan));
    }
    const auto seed_of = [](pun::engine::FxChain& chain, std::size_t slot, int instance) {
        return static_cast<A&>(*chain.unit(slot)->instance[instance]).seed_value();
    };
    CHECK(seed_of(t0, 0, 0) == seed_of(t0_again, 0, 0));
    CHECK(seed_of(t0, 0, 0) == seed_of(t0, 0, 1));
    CHECK(seed_of(t0, 0, 0) != seed_of(t0, 1, 0));
    CHECK(seed_of(t0, 0, 0) != seed_of(t1, 0, 0));

    // Two engines, the same set: the same samples, bit for bit.
    const auto engine_render = [] {
        auto engine = dc_engine(0.3f);
        REQUIRE(engine->set_track_fx(0, 0, EffectType::autopan));
        REQUIRE(engine->set_track_fx_param(0, 0, A::shape, static_cast<float>(A::random)));
        REQUIRE(engine->set_track_fx_param(0, 0, A::division, 6.0f));
        REQUIRE(engine->set_track_fx_param(0, 0, A::depth, 1.0f));
        std::vector<float> out;
        std::vector<float> l;
        std::vector<float> r;
        for (int k = 0; k < 300; ++k) {
            (void)render(*engine, l, r);
            out.insert(out.end(), l.begin(), l.end());
            out.insert(out.end(), r.begin(), r.end());
        }
        return out;
    };
    const auto one = engine_render();
    CHECK(one == engine_render());
}

TEST_CASE("autopan: a mono source keeps its loudness across the sweep", "[fx][autopan]")
{
    for (const int shape : {static_cast<int>(A::sine), static_cast<int>(A::triangle), static_cast<int>(A::square),
                            static_cast<int>(A::random)}) {
        CAPTURE(shape);
        auto e = autopan(free_params(2.0f, 1.0f, shape), 5);
        double beat = 0.0;
        const Out o = run(*e, 1000, beat, 0.5f, 0.5f); // 2.7 s: over 5 cycles
        double worst = 0.0;
        float lo = 1.0f;
        float hi = -1.0f;
        for (std::size_t i = 0; i < o.left.size(); ++i) {
            const double power = static_cast<double>(o.left[i]) * o.left[i] + static_cast<double>(o.right[i]) * o.right[i];
            worst = std::max(worst, std::fabs(db(power / 0.5)));
            lo = std::min(lo, o.left[i] - o.right[i]);
            hi = std::max(hi, o.left[i] - o.right[i]);
        }
        CHECK(worst < 0.5);
        CHECK(worst < 0.001); // in fact exact, to float precision
        CHECK(lo < -0.4f);    // it did move, hard over at both ends
        CHECK(hi > 0.4f);
    }
}

TEST_CASE("autopan: a hard-panned stereo sound collapses onto one side at |p| = 1", "[fx][autopan]")
{
    // SQUARE at 1/4, depth 1: hard right for half a beat, hard left for the other.
    auto left_only = autopan(params(4, 0, 1.0f, A::square));
    double beat = 0.0;
    const Out l = run(*left_only, 400, beat, 0.8f, 0.0f);
    const float g = 1.0f / std::sqrt(2.0f);
    for (const std::size_t i : {std::size_t{6000}, std::size_t{30000}}) { // p = +1: the left input on the right
        CAPTURE(i);
        CHECK(std::fabs(l.left[i]) < 1e-6f);
        CHECK(l.right[i] == Catch::Approx(0.8f * g).margin(1e-6));
    }
    for (const std::size_t i : {std::size_t{18000}, std::size_t{42000}}) { // p = -1: where it was, 3 dB down
        CAPTURE(i);
        CHECK(l.left[i] == Catch::Approx(0.8f * g).margin(1e-6));
        CHECK(l.right[i] == 0.0f);
    }

    auto right_only = autopan(params(4, 0, 1.0f, A::square));
    beat = 0.0;
    const Out r = run(*right_only, 400, beat, 0.0f, 0.8f);
    CHECK(r.left[18000] == Catch::Approx(0.8f * g).margin(1e-6)); // p = -1: the right input on the left
    CHECK(r.right[18000] == 0.0f);
    CHECK(r.left[6000] == 0.0f); // p = +1: stays on the right
    CHECK(r.right[6000] == Catch::Approx(0.8f * g).margin(1e-6));

    // A wide sound at p = +1: both channels on the right.
    auto wide = autopan(params(4, 0, 1.0f, A::square));
    beat = 0.0;
    const Out w = run(*wide, 100, beat, 0.5f, -0.2f);
    CHECK(std::fabs(w.left[6000]) < 1e-6f);
    CHECK(w.right[6000] == Catch::Approx((0.5f - 0.2f) * g).margin(1e-6));
}

TEST_CASE("autopan: restart re-anchors the cycle, unless On Scene Launch is off", "[fx][autopan]")
{
    auto e = autopan(params(5, 1, 1.0f, A::sine)); // 1/8T: not on the bar lines
    double beat = 0.0;
    (void)positions(*e, 6400, beat);
    CHECK(e->anchor_beat() == 0.0);

    const double launch = beat;
    e->set_time({beat, beats_per_frame});
    e->restart();
    CHECK(e->anchor_beat() == launch);
    const auto pos = positions(*e, 12800, beat);
    const double cycle = A::cycle_beats(5, 1);
    // Cycle position 0 (centre) at the launch, reached within 2 ms.
    for (std::size_t i = 96; i < pos.size(); i += 41) {
        const double b = beats_per_frame * static_cast<double>(i);
        REQUIRE(pos[i] == Catch::Approx(A::shape_value(A::sine, b / cycle)).margin(1e-5));
    }
    CHECK(max_jump(pos) <= max_step * 1.0001f);

    // reset() goes back to the grid's origin.
    e->reset();
    CHECK(e->anchor_beat() == 0.0);

    // On Scene Launch off: restart does nothing.
    EffectParams p = params(5, 1, 1.0f, A::sine);
    p.values[A::on_scene_launch] = 0.0f;
    e->set_params(p);
    e->set_time({beat, beats_per_frame});
    e->restart();
    CHECK(e->anchor_beat() == 0.0);
    p.values[A::rate_mode] = 1.0f;
    e->set_params(p);
    (void)positions(*e, 500, beat);
    const double free_at = e->free_position();
    e->restart();
    CHECK(e->free_position() == free_at);
}

TEST_CASE("autopan: copy_state_from carries the cycle over", "[fx][autopan]")
{
    for (const int shape : {static_cast<int>(A::square), static_cast<int>(A::random)}) {
        CAPTURE(shape);
        EffectParams p = free_params(7.0f, 0.8f, shape);
        auto a = autopan(p, 9);
        auto b = autopan(p, 9);
        double beat = 0.0;
        (void)run(*a, 33, beat, 0.3f, 0.6f);
        b->copy_state_from(*a);
        double beat_b = beat;
        const Out oa = run(*a, 200, beat, 0.3f, 0.6f);
        const Out ob = run(*b, 200, beat_b, 0.3f, 0.6f);
        CHECK(oa.left == ob.left);
        CHECK(oa.right == ob.right);
    }
}

TEST_CASE("autopan: DEPTH is modulatable in a chain", "[fx][autopan][modulation]")
{
    pun::engine::FxChain chain(16, 0);
    pun::engine::FxScratch scratch;
    scratch.prepare(block);
    chain.prepare(rate, block, 960);
    REQUIRE(chain.set(0, EffectType::autopan));
    REQUIRE(chain.set_param(0, A::depth, 0.0f));
    REQUIRE(chain.set_param(0, A::division, 4.0f)); // 1/4
    std::vector<float> mod(pun::engine::fx_mod_size, 0.0f);
    const auto spread = [&](bool modulated) {
        float most = 0.0f;
        double beat = 0.0;
        for (int b = 0; b < 200; ++b) {
            std::vector<float> l(block, 0.5f);
            std::vector<float> r(block, 0.5f);
            (void)chain.process(l.data(), r.data(), block, true, scratch, {beat, beats_per_frame},
                                modulated ? mod.data() : nullptr);
            for (std::uint32_t i = 0; i < block; ++i) {
                most = std::max(most, std::fabs(l[i] - r[i]));
            }
            beat += beats_per_frame * block;
        }
        return most;
    };
    CHECK(spread(false) == 0.0f);
    mod[A::depth] = 1.0f; // DEPTH to 1
    CHECK(spread(true) > 0.4f);
}

TEST_CASE("autopan: in a track's chain, synced to the grid while the transport is stopped", "[fx][autopan][engine]")
{
    auto engine = dc_engine(0.5f);
    std::vector<float> l;
    std::vector<float> r;
    (void)render(*engine, l, r);
    const float dry = l[block / 2];
    REQUIRE(dry > 0.0f);
    REQUIRE(r[block / 2] == dry);
    REQUIRE(engine->transport_mode() != Engine::transport_playing);

    REQUIRE(engine->set_track_fx(0, 1, EffectType::autopan));
    const auto set = [&](std::size_t index, float v) { REQUIRE(engine->set_track_fx_param(0, 1, index, v)); };
    set(A::division, 4.0f); // 1/4
    set(A::depth, 1.0f);
    set(A::phase, 90.0f);
    const auto status = engine->track_fx(0);
    CHECK(status.slots[1].type == EffectType::autopan);
    CHECK(status.slots[1].params.values[A::phase] == 90.0f);

    for (int b = 0; b < 12; ++b) { // past the 20 ms fade-in
        (void)render(*engine, l, r);
    }
    for (int b = 0; b < 400; ++b) {
        const double beat = render(*engine, l, r);
        for (std::uint32_t i = 0; i < block; i += 16) {
            const double at = beat + beats_per_frame * static_cast<double>(i);
            const auto m = A::pan_matrix(A::shape_value(A::sine, at + 0.25));
            CAPTURE(b, i);
            REQUIRE(l[i] / dry == Catch::Approx(m[0] + m[1]).margin(1e-4));
            REQUIRE(r[i] / dry == Catch::Approx(m[2] + m[3]).margin(1e-4));
        }
    }

    // A scene launch restarts it from the block it lands in.
    REQUIRE(engine->restart_track_fx(0));
    const double launch = render(*engine, l, r);
    const auto unit = engine->track_fx_chain(0)->unit(1);
    const auto& pan = static_cast<const A&>(*unit->instance[unit->live]);
    CHECK(pan.anchor_beat() == launch);
}

TEST_CASE("autopan: running and restarting in every slot doesn't allocate or lock on the audio thread",
          "[fx][autopan][engine][realtime][rt-guard]")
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
                REQUIRE(engine.set_track_fx(t, s, EffectType::autopan));
                REQUIRE(engine.set_track_fx_param(t, s, A::shape, static_cast<float>(s + t)));
            }
        }
        std::vector<float> l;
        std::vector<float> r;
        for (int round = 0; round < 40; ++round) {
            for (std::size_t t = 0; t < engine.track_count(); ++t) {
                const auto k = static_cast<std::size_t>(round * 5 + static_cast<int>(t) * 3);
                (void)engine.set_track_fx_param(t, k % pun::engine::fx_slot_count, k % pun::engine::effect_param_count, static_cast<float>(k % 6));
                (void)engine.set_track_fx_mix(t, (k + 1) % pun::engine::fx_slot_count, static_cast<float>(k % 3) * 0.5f);
                if (k % 3 == 0) {
                    (void)engine.restart_track_fx(t);
                }
                if (k % 7 == 0) {
                    (void)engine.move_track_fx(t, k % 3, 1);
                }
            }
            for (int b = 0; b < 3; ++b) {
                (void)render(engine, l, r);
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
