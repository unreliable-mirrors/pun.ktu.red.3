// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Track compressor (issue #47, ADR 0067): a fixed stage at the end of every
// track, after its TRACK FX chain and before Level / Pan / MUTE. ON (off by
// default), Thresh, Ratio, Attack, Release, Makeup, AUTO makeup, Knee; a
// gain-reduction meter event.
//
// Measured here: the static curve (hard and soft knee) with held levels,
// the attack and release time constants from steps, makeup and AUTO, the
// stereo link, smooth parameter and ON / OFF changes (largest per-frame
// gain change), OFF bit-exact in the engine, the gain-reduction event, and
// 16 tracks under the audio-thread guard. The numbers are printed for the
// ADR.

#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/track_compressor.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <utility>
#include <vector>

using pun::engine::Command;
using pun::engine::CompParam;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::Event;
using pun::engine::EventType;
using pun::engine::MeterEvent;
using pun::engine::TrackCompressor;

namespace {

constexpr double rate = 48000.0;
constexpr std::uint32_t block = 128;
constexpr std::uint32_t ramp = 960; // 20 ms

double db(double ratio)
{
    return 20.0 * std::log10(ratio);
}

float from_db(double d)
{
    return static_cast<float>(std::pow(10.0, d / 20.0));
}

struct Settings {
    float threshold = -20.0f;
    float ratio = 4.0f;
    float attack = 10.0f;
    float release = 100.0f;
    float makeup = 0.0f;
    float knee = 0.0f;
    bool auto_makeup = false;
};

void apply(TrackCompressor& c, const Settings& s)
{
    REQUIRE(c.set_param(CompParam::threshold, s.threshold));
    REQUIRE(c.set_param(CompParam::ratio, s.ratio));
    REQUIRE(c.set_param(CompParam::attack, s.attack));
    REQUIRE(c.set_param(CompParam::release, s.release));
    REQUIRE(c.set_param(CompParam::makeup, s.makeup));
    REQUIRE(c.set_param(CompParam::knee, s.knee));
    c.set_auto_makeup(s.auto_makeup);
}

// ON and settled (prepared while on: no fade, no ramps).
std::unique_ptr<TrackCompressor> settled(const Settings& s, double sample_rate = rate)
{
    auto c = std::make_unique<TrackCompressor>();
    apply(*c, s);
    c->set_on(true);
    c->prepare(sample_rate, ramp);
    return c;
}

// Runs the compressor over the signal in blocks, in place.
void run(TrackCompressor& c, std::vector<float>& l, std::vector<float>& r)
{
    for (std::size_t at = 0; at < l.size(); at += block) {
        const auto n = static_cast<std::uint32_t>(std::min<std::size_t>(block, l.size() - at));
        c.process(l.data() + at, r.data() + at, n, true);
    }
}

// The gain (dB) a held level gets once settled.
double held_gain_db(const Settings& s, double level_db)
{
    auto c = settled(s);
    const float x = from_db(level_db);
    std::vector<float> l(48000, x);
    std::vector<float> r(48000, -x); // the detector takes |x|
    run(*c, l, r);
    REQUIRE(r.back() == -l.back());
    return db(static_cast<double>(l.back()) / static_cast<double>(x));
}

// The time (frames, interpolated) at which `v` first reaches `level`,
// counting from `from`.
double crossing(const std::vector<double>& v, std::size_t from, double level, bool rising)
{
    for (std::size_t i = from + 1; i < v.size(); ++i) {
        if (rising ? v[i] >= level : v[i] <= level) {
            const double f = (level - v[i - 1]) / (v[i] - v[i - 1]);
            return static_cast<double>(i - 1 - from) + f;
        }
    }
    return -1.0;
}

EngineConfig manual_config()
{
    EngineConfig config = pun::test::manual_pitch_cache({}, 12);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    return config;
}

struct Rendered {
    std::vector<float> left;
    std::vector<float> right;
    std::vector<MeterEvent> gr; // compressor gain-reduction events of track 0
    int channel_meters = 0;
};

Rendered render(Engine& engine, std::uint32_t frames = block)
{
    Rendered out;
    out.left.assign(frames, 0.0f);
    out.right.assign(frames, 0.0f);
    float* outputs[] = {out.left.data(), out.right.data()};
    engine.render(outputs, 2, frames);
    Event e{};
    while (engine.pop_event(e)) {
        if (e.type == EventType::meter && !e.payload.meter.is_main()) {
            if (e.payload.meter.is_compressor_gr()) {
                REQUIRE_FALSE(e.payload.meter.is_fx_slot());
                out.gr.push_back(e.payload.meter);
            } else if (!e.payload.meter.is_fx_slot()) {
                ++out.channel_meters;
            }
        }
    }
    return out;
}

} // namespace

TEST_CASE("track compressor: the static curve and the knee", "[comp]")
{
    // The formula: continuous, with a continuous slope at the knee's edges.
    using pun::engine::comp_gain_reduction_db;
    CHECK(comp_gain_reduction_db(-30.0f, -20.0f, 4.0f, 0.0f) == 0.0f);
    CHECK(comp_gain_reduction_db(-20.0f, -20.0f, 4.0f, 0.0f) == 0.0f);
    CHECK(comp_gain_reduction_db(-10.0f, -20.0f, 4.0f, 0.0f) == Catch::Approx(7.5f));
    CHECK(comp_gain_reduction_db(-23.0f, -20.0f, 4.0f, 6.0f) == 0.0f);
    CHECK(comp_gain_reduction_db(-20.0f, -20.0f, 4.0f, 6.0f) == Catch::Approx(0.75f * 9.0f / 12.0f));
    CHECK(comp_gain_reduction_db(-17.0f, -20.0f, 4.0f, 6.0f) == Catch::Approx(0.75f * 3.0f));
    for (const float knee : {0.0f, 6.0f, 12.0f, 24.0f}) {
        float last = 0.0f;
        float last_slope = 0.0f;
        for (float x = -60.0f; x <= 0.0f; x += 0.01f) {
            const float g = comp_gain_reduction_db(x, -30.0f, 8.0f, knee);
            CHECK(g >= last - 1e-5f); // monotonic
            if (knee > 0.0f) {
                const float slope = (g - last) / 0.01f;
                CHECK(std::fabs(slope - last_slope) < 0.02f); // smooth
                last_slope = slope;
            }
            last = g;
        }
    }

    // Measured: held levels (DC) through the settled compressor, the gain
    // against the curve; ratio 1 does nothing.
    std::printf("track compressor static curve, threshold -20 dB, ratio 4 (gain in dB, measured / formula):\n");
    for (const float knee : {0.0f, 6.0f, 12.0f}) {
        Settings s;
        s.knee = knee;
        std::printf("  knee %4.1f:", static_cast<double>(knee));
        for (const double level : {-40.0, -26.0, -23.0, -21.0, -20.0, -19.0, -17.0, -14.0, -10.0, -3.0, 0.0}) {
            const double measured = held_gain_db(s, level);
            const double expected = -comp_gain_reduction_db(static_cast<float>(level), -20.0f, 4.0f, knee);
            CHECK(measured == Catch::Approx(expected).margin(0.005));
            std::printf(" %.0f: %.3f/%.3f", level, measured, expected);
        }
        std::printf("\n");
    }
    for (const float ratio : {1.0f, 2.0f, 8.0f, 20.0f}) {
        Settings s;
        s.ratio = ratio;
        s.threshold = -30.0f;
        const double measured = held_gain_db(s, -6.0);
        CHECK(measured == Catch::Approx(-24.0 * (1.0 - 1.0 / ratio)).margin(0.005));
        std::printf("  ratio %4.1f: -6 dBFS held, threshold -30: gain %.3f dB (output %.3f dBFS)\n",
                    static_cast<double>(ratio), measured, -6.0 + measured);
    }
    // Below the knee the input passes exactly.
    {
        auto c = settled(Settings{});
        std::vector<float> l = pun::test::sine_wave(220.0, rate, 4800, 0.05);
        std::vector<float> r = l;
        const std::vector<float> in = l;
        run(*c, l, r);
        CHECK(l == in);
        CHECK(r == in);
    }
}

TEST_CASE("track compressor: attack and release time constants", "[comp]")
{
    // A step from below the threshold to 20 dB above it (ratio 20, hard
    // knee: 19 dB of reduction) and back; the reduction is the gain in dB.
    // 63.2% of the way (1 - 1/e) should take the Attack / Release time.
    std::printf("track compressor time constants (63.2%% of the reduction, ms, measured / set):\n");
    for (const double sample_rate : {44100.0, 48000.0, 96000.0}) {
        for (const auto& [attack, release] : {std::pair{0.1f, 5.0f}, std::pair{1.0f, 50.0f}, std::pair{10.0f, 200.0f},
                                              std::pair{100.0f, 2000.0f}}) {
            Settings s;
            s.ratio = 20.0f;
            s.attack = attack;
            s.release = release;
            auto c = settled(s, sample_rate);
            // Long enough to settle within 0.01 dB (8 time constants), and to
            // pass the release's 1 - 1/e with room.
            const auto at_frames = static_cast<std::size_t>(sample_rate * std::max(0.5, attack * 0.008));
            const auto rel_frames = static_cast<std::size_t>(sample_rate * release * 0.003);
            const std::size_t n = at_frames + rel_frames;
            std::vector<float> l(n);
            for (std::size_t i = 0; i < n; ++i) {
                l[i] = i < at_frames ? 1.0f : 0.01f; // 0 dBFS, then -40 dBFS
            }
            std::vector<float> r = l;
            const std::vector<float> in = l;
            run(*c, l, r);
            std::vector<double> gr(n);
            for (std::size_t i = 0; i < n; ++i) {
                gr[i] = -db(static_cast<double>(l[i]) / static_cast<double>(in[i]));
            }
            const double full = 19.0;
            const double settled_at = gr[at_frames - 1];
            CHECK(settled_at == Catch::Approx(full).margin(0.01));
            // Attack: from frame 0 (the step is at the start).
            std::vector<double> from0(n + 1, 0.0);
            std::copy(gr.begin(), gr.end(), from0.begin() + 1);
            const double t_att = crossing(from0, 0, full * (1.0 - std::exp(-1.0)), true) * 1000.0 / sample_rate;
            const double t_rel =
                crossing(gr, at_frames - 1, settled_at * std::exp(-1.0), false) * 1000.0 / sample_rate;
            // Within a frame, and 0.5%.
            const double frame_ms = 1000.0 / sample_rate;
            CHECK(std::fabs(t_att - attack) <= frame_ms + 0.005 * attack);
            CHECK(std::fabs(t_rel - release) <= frame_ms + 0.005 * release);
            std::printf("  %5.0f Hz: attack %.3f / %.1f, release %.2f / %.0f\n", sample_rate, t_att,
                        static_cast<double>(attack), t_rel, static_cast<double>(release));
        }
    }
}

TEST_CASE("track compressor: makeup and AUTO", "[comp]")
{
    // Makeup raises everything: below the threshold by the makeup exactly.
    for (const float makeup : {0.0f, 6.0f, 12.0f, 24.0f}) {
        Settings s;
        s.makeup = makeup;
        CHECK(held_gain_db(s, -40.0) == Catch::Approx(makeup).margin(1e-4));
        CHECK(held_gain_db(s, -10.0) == Catch::Approx(makeup - 7.5).margin(0.005));
    }
    // AUTO: (1 - 1 / ratio) x -threshold. A held 0 dBFS (hard knee) comes
    // out at 0 dBFS; the Makeup knob is ignored while AUTO is on.
    using pun::engine::comp_auto_makeup_db;
    CHECK(comp_auto_makeup_db(-20.0f, 4.0f) == Catch::Approx(15.0f));
    CHECK(comp_auto_makeup_db(-30.0f, 1.0f) == 0.0f);
    std::printf("track compressor AUTO makeup (dB, and a held 0 dBFS's output level):\n");
    for (const float threshold : {-6.0f, -20.0f, -40.0f}) {
        for (const float ratio : {2.0f, 4.0f, 20.0f}) {
            Settings s;
            s.threshold = threshold;
            s.ratio = ratio;
            s.makeup = 9.0f; // ignored
            s.auto_makeup = true;
            const double out_db = held_gain_db(s, 0.0);
            CHECK(out_db == Catch::Approx(0.0).margin(0.005));
            const double below = held_gain_db(s, threshold - 10.0);
            CHECK(below == Catch::Approx(comp_auto_makeup_db(threshold, ratio)).margin(1e-3));
            std::printf("  T %5.1f R %4.1f: makeup %.2f, 0 dBFS -> %.4f dBFS\n", static_cast<double>(threshold),
                        static_cast<double>(ratio), static_cast<double>(comp_auto_makeup_db(threshold, ratio)),
                        out_db);
        }
    }
    TrackCompressor c;
    apply(c, Settings{-20.0f, 4.0f, 10.0f, 100.0f, 3.0f, 0.0f, true});
    CHECK(c.status().makeup_applied_db == Catch::Approx(15.0f));
    c.set_auto_makeup(false);
    CHECK(c.status().makeup_applied_db == 3.0f);
}

TEST_CASE("track compressor: the sides are linked", "[comp]")
{
    // A loud left and a quiet right get the same gain: the image stays.
    Settings s;
    auto c = settled(s);
    std::vector<float> l(24000, 0.5f);
    std::vector<float> r(24000, 0.01f);
    run(*c, l, r);
    const double gl = static_cast<double>(l.back()) / 0.5;
    const double gr = static_cast<double>(r.back()) / 0.01;
    CHECK(gl == Catch::Approx(gr).epsilon(1e-6));
    CHECK(-db(gl) == Catch::Approx(pun::engine::comp_gain_reduction_db(static_cast<float>(db(0.5)), -20.0f, 4.0f, 0.0f))
                         .margin(0.005));
    // And the other way round.
    auto c2 = settled(s);
    std::vector<float> l2(24000, -0.01f);
    std::vector<float> r2(24000, 0.5f);
    run(*c2, l2, r2);
    CHECK(static_cast<double>(r2.back()) / 0.5 == Catch::Approx(gl).epsilon(1e-6));
    CHECK(static_cast<double>(l2.back()) / -0.01 == Catch::Approx(gl).epsilon(1e-6));
}

TEST_CASE("track compressor: parameter and ON / OFF changes don't click", "[comp]")
{
    // A held -6 dBFS; each change while it plays. The gain per frame is
    // the output over the input: its largest change from one frame to the
    // next (dB) shows a step. Without the ramps, a makeup or ON step would
    // be the whole change in one frame.
    struct Change {
        const char* name;
        void (*apply)(TrackCompressor&);
        double whole_db; // the change in the settled gain
    };
    const Change changes[] = {
        {"makeup 0 -> 12", [](TrackCompressor& c) { (void)c.set_param(CompParam::makeup, 12.0f); }, 12.0},
        {"AUTO on", [](TrackCompressor& c) { c.set_auto_makeup(true); }, 15.0},
        {"threshold -20 -> -50", [](TrackCompressor& c) { (void)c.set_param(CompParam::threshold, -50.0f); }, -22.5},
        {"ratio 4 -> 20", [](TrackCompressor& c) { (void)c.set_param(CompParam::ratio, 20.0f); }, -2.796},
        {"knee 0 -> 24", [](TrackCompressor& c) { (void)c.set_param(CompParam::knee, 24.0f); }, 0.0},
        {"attack 10 -> 0.1", [](TrackCompressor& c) { (void)c.set_param(CompParam::attack, 0.1f); }, 0.0},
        {"OFF", [](TrackCompressor& c) { c.set_on(false); }, 10.5},
    };
    std::printf("track compressor changes, a held -6 dBFS (largest gain step per frame, dB):\n");
    for (const Change& ch : changes) {
        Settings s;
        s.attack = 10.0f;
        auto c = settled(s);
        const float x = 0.5f;
        std::vector<float> l(48000, x);
        std::vector<float> r(48000, x);
        const std::size_t at = 188 * block; // a block's start
        for (std::size_t i = 0; i < l.size(); i += block) {
            if (i == at) {
                ch.apply(*c);
            }
            c->process(l.data() + i, r.data() + i, block, true);
        }
        double largest = 0.0;
        for (std::size_t i = at; i < l.size(); ++i) {
            largest = std::max(largest, std::fabs(db(static_cast<double>(l[i]) / static_cast<double>(l[i - 1]))));
        }
        const double before = db(static_cast<double>(l[at - 1]) / x);
        const double after = db(static_cast<double>(l.back()) / x);
        if (ch.whole_db != 0.0) {
            CHECK(after - before == Catch::Approx(ch.whole_db).margin(0.05));
        }
        CHECK(largest < 0.05);
        std::printf("  %-22s settled %+7.2f dB, largest step %.4f dB\n", ch.name, after - before, largest);
    }
    // ON from OFF fades in, from no reduction.
    {
        TrackCompressor c;
        apply(c, Settings{});
        c.prepare(rate, ramp);
        CHECK_FALSE(c.running());
        std::vector<float> l(48000, 0.5f);
        std::vector<float> r(48000, 0.5f);
        for (std::size_t i = 0; i < l.size(); i += block) {
            if (i == 38 * block) {
                c.set_on(true);
            }
            c.process(l.data() + i, r.data() + i, block, true);
        }
        CHECK(l[38 * block - 1] == 0.5f);
        double largest = 0.0;
        for (std::size_t i = 38 * block; i < l.size(); ++i) {
            largest = std::max(largest, std::fabs(db(static_cast<double>(l[i]) / static_cast<double>(l[i - 1]))));
        }
        CHECK(largest < 0.05);
        CHECK(db(static_cast<double>(l.back()) / 0.5) == Catch::Approx(-0.75 * (db(0.5) + 20.0)).margin(0.005));
        std::printf("  %-22s settled %+7.2f dB, largest step %.4f dB\n", "ON", db(static_cast<double>(l.back()) / 0.5),
                    largest);
    }
}

TEST_CASE("track compressor: a silent bus releases and OFF rests", "[comp]")
{
    Settings s;
    s.release = 50.0f;
    auto c = settled(s);
    std::vector<float> l(4800, 1.0f);
    std::vector<float> r(4800, 1.0f);
    run(*c, l, r);
    const float gr = c->gain_reduction_db();
    CHECK(gr == Catch::Approx(15.0f).margin(0.01f));
    // 50 ms of silence: e^-1 of it, the same as process() with zeros.
    std::vector<float> z(2400, 0.0f);
    for (std::size_t i = 0; i < z.size(); i += 120) {
        c->process(z.data() + i, z.data() + i, 120, false);
    }
    CHECK(c->gain_reduction_db() == Catch::Approx(gr * std::exp(-1.0f)).epsilon(1e-4));
    CHECK(std::all_of(z.begin(), z.end(), [](float v) { return v == 0.0f; }));
    // OFF: fades over the ramp, then stops running (and has no reduction).
    c->set_on(false);
    for (std::uint32_t done = 0; done < ramp; done += block) {
        CHECK(c->running());
        c->process(l.data(), r.data(), block, true);
    }
    c->process(l.data(), r.data(), block, true);
    CHECK_FALSE(c->running());
    CHECK(c->gain_reduction_db() == 0.0f);
}

TEST_CASE("track compressor: parameters, ranges and names", "[comp]")
{
    TrackCompressor c;
    const auto st = c.status();
    CHECK_FALSE(st.on);
    CHECK_FALSE(st.auto_makeup);
    CHECK(st.params[0] == -18.0f);
    CHECK(st.params[1] == 4.0f);
    CHECK(st.params[2] == 10.0f);
    CHECK(st.params[3] == 100.0f);
    CHECK(st.params[4] == 0.0f);
    CHECK(st.params[5] == 6.0f);
    CHECK(c.set_param(CompParam::threshold, -100.0f));
    CHECK(c.param(CompParam::threshold) == -60.0f);
    CHECK(c.set_param(CompParam::ratio, 0.5f));
    CHECK(c.param(CompParam::ratio) == 1.0f);
    CHECK(c.set_param(CompParam::attack, 1000.0f));
    CHECK(c.param(CompParam::attack) == 100.0f);
    CHECK(c.set_param(CompParam::release, 0.0f));
    CHECK(c.param(CompParam::release) == 5.0f);
    CHECK(c.set_param(CompParam::makeup, 99.0f));
    CHECK(c.param(CompParam::makeup) == 24.0f);
    CHECK(c.set_param(CompParam::knee, -1.0f));
    CHECK(c.param(CompParam::knee) == 0.0f);
    CHECK_FALSE(c.set_param(CompParam::knee, std::nanf("")));
    CHECK(c.param(CompParam::knee) == 0.0f);
    CHECK(std::string(pun::engine::comp_param_info(CompParam::threshold).name) == "Thresh");
    CHECK(std::string(pun::engine::comp_param_info(CompParam::knee).name) == "Knee");

    auto engine = std::make_unique<Engine>(manual_config());
    CHECK(engine->set_track_comp_on(3, true));
    CHECK(engine->set_track_comp_auto_makeup(3, true));
    CHECK(engine->set_track_comp_param(3, CompParam::ratio, 8.0f));
    CHECK(engine->track_comp(3).on);
    CHECK(engine->track_comp(3).auto_makeup);
    CHECK(engine->track_comp(3).params[1] == 8.0f);
    CHECK(engine->track_comp(3).makeup_applied_db == Catch::Approx(18.0f * 7.0f / 8.0f));
    CHECK_FALSE(engine->track_comp(2).on);
    const std::size_t out = engine->track_count();
    CHECK_FALSE(engine->set_track_comp_on(out, true));
    CHECK_FALSE(engine->set_track_comp_auto_makeup(out, true));
    CHECK_FALSE(engine->set_track_comp_param(out, CompParam::ratio, 2.0f));
    CHECK_FALSE(engine->set_track_comp_param(0, CompParam::ratio, std::nanf("")));
    CHECK_FALSE(engine->track_comp(out).on);
    CHECK(engine->track_compressor(out) == nullptr);
    CHECK(engine->track_compressor(0) != nullptr);
}

TEST_CASE("track compressor: OFF is bit-exact in the engine", "[comp][engine]")
{
    // Three engines play the same notes: one never touched, one with every
    // setting moved but OFF, one ON for a while and then OFF again. After
    // the fade out, all three are the same, bit for bit.
    auto make = [] {
        auto e = std::make_unique<Engine>(manual_config());
        e->set_master_limit_on(false); // timing / bit-exact MAIN: no limiter delay (issue #51)
        e->prepare(rate, block);
        pun::test::publish_a440(*e);
        REQUIRE(e->push_command(Command::make_note_on(69, 1.0f, 0, 0)));
        REQUIRE(e->push_command(Command::make_note_on(76, 0.7f, 0, 0)));
        return e;
    };
    auto plain = make();
    auto moved = make();
    auto toggled = make();
    for (auto* e : {moved.get(), toggled.get()}) {
        REQUIRE(e->set_track_comp_param(0, CompParam::threshold, -40.0f));
        REQUIRE(e->set_track_comp_param(0, CompParam::ratio, 10.0f));
        REQUIRE(e->set_track_comp_param(0, CompParam::makeup, 6.0f));
        REQUIRE(e->set_track_comp_auto_makeup(0, true));
    }
    REQUIRE(toggled->set_track_comp_on(0, true));
    bool differed = false;
    for (int b = 0; b < 200; ++b) {
        if (b == 60) {
            REQUIRE(toggled->set_track_comp_on(0, false));
        }
        const Rendered p = render(*plain);
        const Rendered m = render(*moved);
        const Rendered t = render(*toggled);
        CHECK(m.left == p.left);
        CHECK(m.right == p.right);
        if (b < 60) {
            differed = differed || t.left != p.left;
        } else if (b >= 60 + static_cast<int>(ramp / block) + 1) {
            CHECK(t.left == p.left);
            CHECK(t.right == p.right);
        }
    }
    CHECK(differed);
    CHECK_FALSE(toggled->track_compressor(0)->running());
}

TEST_CASE("track compressor: in a track's channel, with its gain-reduction event", "[comp][engine]")
{
    auto engine = std::make_unique<Engine>(manual_config());
    engine->prepare(rate, block);
    engine->publish(0, pun::test::sampler_snapshot(pun::test::dc_sample(0.25f, 480000), 60,
                                                   pun::test::instant_envelope()));
    REQUIRE(engine->push_command(Command::make_note_on(60, 1.0f, 0, 0)));
    Rendered first = render(*engine);
    const float dry = first.left[block / 2];
    REQUIRE(dry > 0.0f);
    CHECK(first.gr.empty());
    for (int b = 0; b < 20; ++b) {
        CHECK(render(*engine).gr.empty()); // OFF: no gain-reduction events
    }

    // 12 dB over the threshold, ratio 4, hard knee: 9 dB of reduction,
    // and the Level after it.
    const float threshold = static_cast<float>(db(dry)) - 12.0f;
    REQUIRE(engine->set_track_comp_param(0, CompParam::threshold, threshold));
    REQUIRE(engine->set_track_comp_param(0, CompParam::knee, 0.0f));
    REQUIRE(engine->set_track_comp_param(0, CompParam::attack, 1.0f));
    REQUIRE(engine->set_track_comp_on(0, true));
    REQUIRE(engine->set_track_level(0, -6.0f));
    std::vector<MeterEvent> gr;
    Rendered last;
    for (int b = 0; b < 100; ++b) {
        last = render(*engine);
        gr.insert(gr.end(), last.gr.begin(), last.gr.end());
    }
    CHECK(last.left[block / 2] == Catch::Approx(dry * from_db(-9.0 - 6.0)).epsilon(1e-4));
    CHECK(last.left == last.right);
    REQUIRE(gr.size() >= 5);
    CHECK(gr.back().channel == 0u);
    CHECK(gr.back().left == Catch::Approx(9.0f).margin(0.01f));
    CHECK(gr.back().right == Catch::Approx(9.0f).margin(0.01f));
    for (const auto& m : gr) {
        CHECK(m.left >= m.right);
        CHECK(m.left <= 9.01f);
    }

    // Raised by the makeup: 9 dB gives the reduction back.
    REQUIRE(engine->set_track_comp_param(0, CompParam::makeup, 9.0f));
    for (int b = 0; b < 20; ++b) {
        last = render(*engine);
    }
    CHECK(last.left[block / 2] == Catch::Approx(dry * from_db(-6.0)).epsilon(1e-4));

    // OFF: back to the plain channel, one 0 / 0, then no more.
    REQUIRE(engine->set_track_comp_on(0, false));
    gr.clear();
    for (int b = 0; b < 100; ++b) {
        last = render(*engine);
        gr.insert(gr.end(), last.gr.begin(), last.gr.end());
    }
    CHECK(last.left[block / 2] == Catch::Approx(dry * pun::engine::level_gain(-6.0f)).epsilon(1e-6));
    REQUIRE_FALSE(gr.empty());
    CHECK(gr.back().left == 0.0f);
    CHECK(gr.back().right == 0.0f);
    CHECK(std::count_if(gr.begin(), gr.end(), [](const MeterEvent& m) { return m.left == 0.0f; }) == 1);
}

TEST_CASE("track compressor: 16 tracks don't allocate or lock on the audio thread",
          "[comp][engine][realtime][rt-guard]")
{
    if constexpr (pun::engine::audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        EngineConfig config = manual_config();
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        engine.prepare(rate, block);
        for (std::size_t t = 0; t < engine.track_count(); ++t) {
            engine.publish(t, pun::test::sampler_snapshot(pun::test::dc_sample(0.3f, 96000), 60,
                                                          pun::test::instant_envelope()));
            REQUIRE(engine.push_command(Command::make_note_on(60, 1.0f, 0, static_cast<std::uint8_t>(t))));
            REQUIRE(engine.set_track_comp_on(t, true));
            REQUIRE(engine.set_track_fx(t, 0, pun::engine::EffectType::distortion));
        }
        for (int round = 0; round < 60; ++round) {
            for (std::size_t t = 0; t < engine.track_count(); ++t) {
                const auto k = static_cast<std::size_t>(round * 5 + static_cast<int>(t) * 3);
                (void)engine.set_track_comp_param(t, CompParam::threshold, -static_cast<float>(k % 60));
                (void)engine.set_track_comp_param(t, CompParam::ratio, 1.0f + static_cast<float>(k % 20));
                (void)engine.set_track_comp_param(t, CompParam::attack, 0.1f + static_cast<float>(k % 7));
                (void)engine.set_track_comp_param(t, CompParam::release, 5.0f + static_cast<float>(k % 11) * 50.0f);
                (void)engine.set_track_comp_param(t, CompParam::makeup, static_cast<float>(k % 25));
                (void)engine.set_track_comp_param(t, CompParam::knee, static_cast<float>(k % 13));
                (void)engine.set_track_comp_auto_makeup(t, k % 3 == 0);
                if (k % 11 == 0) {
                    (void)engine.set_track_comp_on(t, !engine.track_comp(t).on);
                }
            }
            for (int b = 0; b < 3; ++b) {
                const Rendered out = render(engine);
                for (const float v : out.left) {
                    REQUIRE(std::isfinite(v));
                }
            }
        }
        CHECK(log.total() == 0);
    } else {
        SUCCEED("guard compiled out in release builds");
    }
}
