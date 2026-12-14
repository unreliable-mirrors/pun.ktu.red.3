// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// MASTER chain (issue #51, ADR 0066): MAIN through a fixed COMP â–¸ LIMIT,
// then the master fader (cut only), then the CLIP latch; master meter
// events (MAIN after the fader, both gain reductions, CLIP).
//
// Measured here: the limiter's latency, the ceiling held (sample peaks
// always; true peaks measured with a 16x reconstruction of the output),
// quiet material bit for bit apart from the delay, the gain's ramp and
// release, click-free ON / OFF / Lookahead / True Peak changes, the master
// compressor's curve in the engine, the fader, CLIP latching and clearing,
// the events, master takes shifted by the latency, and the chain under the
// audio-thread guard. The numbers are printed for the ADR.

#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/master_limiter.hpp>
#include <pun/engine/track_compressor.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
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
using pun::engine::LimitParam;
using pun::engine::MasterLimiter;
using pun::engine::MeterEvent;

namespace {

constexpr double rate = 48000.0;
constexpr std::uint32_t block = 128;
constexpr double pi = 3.14159265358979323846;
constexpr std::uint32_t tp_half = pun::engine::tp_half_frames;

double db(double ratio)
{
    return 20.0 * std::log10(ratio);
}

float from_db(double d)
{
    return static_cast<float>(std::pow(10.0, d / 20.0));
}

// A small deterministic noise source in [-1, 1).
struct Lcg {
    std::uint32_t s = 12345u;
    float next()
    {
        s = s * 1664525u + 1013904223u;
        return static_cast<float>(s >> 8) / 8388608.0f - 1.0f;
    }
};

struct Stereo {
    std::vector<float> l;
    std::vector<float> r;
};

// Runs the limiter over the signal in blocks of `n`, in place.
void run(MasterLimiter& lim, Stereo& s, std::uint32_t n = block)
{
    for (std::size_t at = 0; at < s.l.size(); at += n) {
        const auto k = static_cast<std::uint32_t>(std::min<std::size_t>(n, s.l.size() - at));
        lim.process(s.l.data() + at, s.r.data() + at, k);
    }
}

std::unique_ptr<MasterLimiter> limiter(bool true_peak = true, float lookahead_ms = 1.0f, double sample_rate = rate)
{
    auto lim = std::make_unique<MasterLimiter>();
    lim->set_true_peak(true_peak);
    REQUIRE(lim->set_param(LimitParam::lookahead, lookahead_ms));
    lim->prepare(sample_rate);
    return lim;
}

// The true peak of a signal: a 16x reconstruction with a long windowed
// sinc (96 taps per phase, Kaiser beta 12), the largest |value| at the
// samples and the 15 points between each pair (the edges skipped).
double true_peak(const std::vector<float>& x)
{
    constexpr int over = 16;
    constexpr int half = 48;
    auto i0 = [](double v) {
        double sum = 1.0;
        double term = 1.0;
        for (int k = 1; k < 50; ++k) {
            const double h = v / (2.0 * k);
            term *= h * h;
            sum += term;
        }
        return sum;
    };
    const double beta = 12.0;
    std::vector<std::vector<double>> taps(over, std::vector<double>(2 * half));
    for (int p = 1; p < over; ++p) {
        double sum = 0.0;
        for (int j = 0; j < 2 * half; ++j) {
            const double t = static_cast<double>(p) / over - (j - (half - 1));
            const double u = t / half;
            taps[p][j] = std::sin(pi * t) / (pi * t) * i0(beta * std::sqrt(std::max(0.0, 1.0 - u * u))) / i0(beta);
            sum += taps[p][j];
        }
        for (double& c : taps[p]) {
            c /= sum;
        }
    }
    double peak = 0.0;
    for (std::size_t n = half; n + half < x.size(); ++n) {
        peak = std::max(peak, static_cast<double>(std::fabs(x[n])));
        for (int p = 1; p < over; ++p) {
            double v = 0.0;
            for (int j = 0; j < 2 * half; ++j) {
                v += taps[p][j] * x[n - (half - 1) + j];
            }
            peak = std::max(peak, std::fabs(v));
        }
    }
    return peak;
}

double sample_peak(const std::vector<float>& x)
{
    double peak = 0.0;
    for (const float v : x) {
        peak = std::max(peak, static_cast<double>(std::fabs(v)));
    }
    return peak;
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
    std::vector<MeterEvent> main; // MAIN after the fader
    std::vector<MeterEvent> comp_gr;
    std::vector<MeterEvent> limit_gr;
    std::vector<MeterEvent> clip;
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
        if (e.type != EventType::meter || !e.payload.meter.is_main()) {
            continue;
        }
        const MeterEvent& m = e.payload.meter;
        REQUIRE_FALSE(m.is_fx_slot());
        if (m.is_compressor_gr()) {
            out.comp_gr.push_back(m);
        } else if (m.is_limiter_gr()) {
            out.limit_gr.push_back(m);
        } else if (m.is_clip()) {
            out.clip.push_back(m);
        } else {
            REQUIRE(m.slot == MeterEvent::channel_output);
            out.main.push_back(m);
        }
    }
    return out;
}

void append(Rendered& to, const Rendered& from)
{
    to.left.insert(to.left.end(), from.left.begin(), from.left.end());
    to.right.insert(to.right.end(), from.right.begin(), from.right.end());
    to.main.insert(to.main.end(), from.main.begin(), from.main.end());
    to.comp_gr.insert(to.comp_gr.end(), from.comp_gr.begin(), from.comp_gr.end());
    to.limit_gr.insert(to.limit_gr.end(), from.limit_gr.begin(), from.limit_gr.end());
    to.clip.insert(to.clip.end(), from.clip.begin(), from.clip.end());
}

Rendered render_blocks(Engine& engine, int blocks)
{
    Rendered all;
    for (int b = 0; b < blocks; ++b) {
        append(all, render(engine));
    }
    return all;
}

// An engine playing a DC of `value` on track 0 (instant envelope); `setup`
// runs before prepare(), so the master starts at its settings.
template <typename Setup>
std::unique_ptr<Engine> dc_engine(float value, Setup setup)
{
    auto engine = std::make_unique<Engine>(manual_config());
    setup(*engine);
    engine->prepare(rate, block);
    engine->publish(0, pun::test::sampler_snapshot(pun::test::dc_sample(value, 480000), 60,
                                                   pun::test::instant_envelope()));
    REQUIRE(engine->push_command(Command::make_note_on(60, 1.0f, 0, 0)));
    return engine;
}

} // namespace

TEST_CASE("master limiter: parameters, defaults and latency", "[master][limit]")
{
    MasterLimiter lim;
    const auto s = lim.status();
    CHECK(s.on);
    CHECK(s.true_peak);
    CHECK(s.params[0] == -0.3f);
    CHECK(s.params[1] == 50.0f);
    CHECK(s.params[2] == 1.0f);
    CHECK(std::string(pun::engine::limit_param_info(LimitParam::ceiling).name) == "Ceiling");
    CHECK(lim.set_param(LimitParam::ceiling, 3.0f));
    CHECK(lim.param(LimitParam::ceiling) == 0.0f);
    CHECK(lim.set_param(LimitParam::lookahead, 50.0f));
    CHECK(lim.param(LimitParam::lookahead) == 5.0f);
    CHECK(lim.set_param(LimitParam::release, 0.0f));
    CHECK(lim.param(LimitParam::release) == 1.0f);
    CHECK_FALSE(lim.set_param(LimitParam::ceiling, std::numeric_limits<float>::quiet_NaN()));

    // Latency = lookahead frames + 8 with True Peak.
    using pun::engine::limit_latency_frames;
    CHECK(limit_latency_frames(1.0f, true, 48000.0) == 48u + tp_half);
    CHECK(limit_latency_frames(1.0f, false, 48000.0) == 48u);
    CHECK(limit_latency_frames(1.0f, true, 44100.0) == 44u + tp_half);
    CHECK(limit_latency_frames(1.0f, true, 96000.0) == 96u + tp_half);
    CHECK(limit_latency_frames(0.0f, true, 48000.0) == tp_half);
    CHECK(limit_latency_frames(0.0f, false, 48000.0) == 0u);
    CHECK(limit_latency_frames(5.0f, true, 48000.0) == 240u + tp_half);

    auto engine = std::make_unique<Engine>(manual_config());
    engine->prepare(rate, block);
    CHECK(engine->output_latency() == 48u + tp_half);
    CHECK(engine->master_limit().latency_frames == 48u + tp_half);
    std::printf("master limiter latency (default: lookahead 1 ms, True Peak): 44.1 kHz %u, 48 kHz %u, 96 kHz %u "
                "frames (%.3f ms at 48 kHz); no lookahead, TP on %u, both off 0\n",
                limit_latency_frames(1.0f, true, 44100.0), limit_latency_frames(1.0f, true, 48000.0),
                limit_latency_frames(1.0f, true, 96000.0), (48.0 + tp_half) / 48.0, limit_latency_frames(0.0f, true, 48000.0));

    // Changing it: from the middle of the fade on.
    engine->set_master_limit_true_peak(false);
    (void)render_blocks(*engine, 4);
    CHECK(engine->output_latency() == 48u);
    REQUIRE(engine->set_master_limit_param(LimitParam::lookahead, 0.0f));
    (void)render_blocks(*engine, 4);
    CHECK(engine->output_latency() == 0u);
    engine->set_master_limit_on(false);
    REQUIRE(engine->set_master_limit_param(LimitParam::lookahead, 2.0f));
    engine->set_master_limit_true_peak(true);
    (void)render_blocks(*engine, 4);
    CHECK(engine->output_latency() == 0u);
    CHECK_FALSE(engine->master_limiter().running());
    engine->set_master_limit_on(true);
    (void)render_blocks(*engine, 4);
    CHECK(engine->output_latency() == 96u + tp_half);
}

TEST_CASE("master limiter: quiet material passes bit for bit, late by the latency", "[master][limit]")
{
    // In the limiter: a sine at -2 dBFS (over the block bound, so every
    // frame is computed, but no frame needs a reduction), noise at -12 dBFS
    // (under the bound), and the same after a loud burst has released.
    for (const bool tp : {true, false}) {
        for (const float look : {1.0f, 0.0f, 5.0f}) {
            const std::uint32_t latency = pun::engine::limit_latency_frames(look, tp, rate);
            auto lim = limiter(tp, look);
            Lcg noise;
            Stereo in;
            const std::size_t n = 96000;
            for (std::size_t i = 0; i < n; ++i) {
                float a;
                float b;
                if (i < 12000) { // 250 periods: starts and ends at a zero crossing
                    a = from_db(-2.0) * static_cast<float>(std::sin(2.0 * pi * 1000.0 * static_cast<double>(i) / rate));
                    b = -a;
                } else if (i < 24000) {
                    a = 0.25f * noise.next();
                    b = 0.25f * noise.next();
                } else if (i < 26000) {
                    a = 3.0f * noise.next(); // loud
                    b = 3.0f * noise.next();
                } else {
                    a = 0.25f * noise.next();
                    b = 0.25f * noise.next();
                }
                in.l.push_back(a);
                in.r.push_back(b);
            }
            Stereo out = in;
            run(*lim, out, 100);
            for (std::size_t i = 0; i < latency; ++i) {
                REQUIRE(out.l[i] == 0.0f);
            }
            std::size_t first_diff = 0;
            bool same = true;
            // Before the burst, and once released to within 1e-5 of unity
            // (ln(1e5) x 50 ms, ~0.6 s, after it).
            for (std::size_t i = 0; i + latency < n; ++i) {
                if (i >= 24000 - latency - 64 && i < 56000) {
                    continue;
                }
                if (out.l[i + latency] != in.l[i] || out.r[i + latency] != in.r[i]) {
                    if (same) {
                        first_diff = i;
                    }
                    same = false;
                }
            }
            INFO("tp " << tp << " look " << look << " first difference at " << first_diff);
            CHECK(same);
        }
    }

    // In the engine: A440 played through the default chain is MAIN with
    // the limiter off, 48 + tp_half_frames late, bit for bit.
    auto make = [](bool on) {
        auto e = std::make_unique<Engine>(manual_config());
        e->set_master_limit_on(on);
        e->prepare(rate, block);
        pun::test::publish_a440(*e);
        REQUIRE(e->push_command(Command::make_note_on(69, 0.4f, 0, 0)));
        REQUIRE(e->push_command(Command::make_note_on(76, 0.3f, 0, 0)));
        return e;
    };
    auto off = make(false);
    auto on = make(true);
    const Rendered a = render_blocks(*off, 200);
    const Rendered b = render_blocks(*on, 200);
    REQUIRE(sample_peak(a.left) > 0.1);
    REQUIRE(sample_peak(a.left) < 0.9);
    const std::size_t d = on->output_latency();
    REQUIRE(d == 48u + tp_half);
    bool same = true;
    for (std::size_t i = 0; i + d < a.left.size(); ++i) {
        same = same && b.left[i + d] == a.left[i] && b.right[i + d] == a.right[i];
    }
    CHECK(same);
}

TEST_CASE("master limiter: the ceiling holds, sample and true peak", "[master][limit]")
{
    struct Signal {
        const char* name;
        Stereo s;
    };
    std::vector<Signal> signals;
    const std::size_t n = 12000;
    auto sine = [&](const char* name, double hz, double gain_db, double phase) {
        Signal sig{name, {}};
        for (std::size_t i = 0; i < n; ++i) {
            const auto v = static_cast<float>(from_db(gain_db) * std::sin(2.0 * pi * hz * static_cast<double>(i) / rate + phase));
            sig.s.l.push_back(v);
            sig.s.r.push_back(v * 0.5f);
        }
        signals.push_back(std::move(sig));
    };
    sine("sine 100 Hz +12 dB", 100.0, 12.0, 0.0);
    sine("sine 1 kHz +12 dB", 1000.0, 12.0, 0.3);
    sine("sine 5 kHz +12 dB", 5000.0, 12.0, 0.1);
    sine("sine fs/4, 45 deg (ISP +3 dB)", 12000.0, 6.0, pi / 4.0);
    sine("sine 11 kHz +6 dB", 11025.0, 6.0, 0.7);
    sine("sine 17 kHz +6 dB", 17000.0, 6.0, 0.2);
    {
        Signal sig{"noise +12 dB", {}};
        Lcg g;
        for (std::size_t i = 0; i < n; ++i) {
            sig.s.l.push_back(4.0f * g.next());
            sig.s.r.push_back(4.0f * g.next());
        }
        signals.push_back(std::move(sig));
    }
    {
        // Drum-like hits: silence, then a decaying 120 Hz + noise burst
        // starting at full level (+12 dB), every 100 ms.
        Signal sig{"hits +12 dB", {}};
        Lcg g;
        for (std::size_t i = 0; i < n; ++i) {
            const std::size_t k = i % 4800;
            const double env = k < 2400 ? 4.0 * std::exp(-static_cast<double>(k) / 600.0) : 0.0;
            const double v = env * (0.7 * std::sin(2.0 * pi * 120.0 * static_cast<double>(k) / rate) + 0.3 * g.next());
            sig.s.l.push_back(static_cast<float>(v));
            sig.s.r.push_back(static_cast<float>(-v));
        }
        signals.push_back(std::move(sig));
    }
    {
        // Alternating +-4 squares of 1..3 frames: the worst inter-sample peaks.
        Signal sig{"pulses +12 dB", {}};
        Lcg g;
        float v = 4.0f;
        for (std::size_t i = 0; i < n;) {
            const auto len = 1 + static_cast<std::size_t>((g.next() + 1.0f) * 1.5f);
            for (std::size_t k = 0; k < len && i < n; ++k, ++i) {
                sig.s.l.push_back(v);
                sig.s.r.push_back(v * 0.25f);
            }
            v = -v;
        }
        signals.push_back(std::move(sig));
    }

    // The same three band-limited to 0.42 fs (20 kHz at 48 kHz): a 127-tap
    // windowed-sinc low-pass.
    {
        const std::size_t full = signals.size();
        for (std::size_t s = full - 3; s < full; ++s) {
            constexpr int half = 63;
            std::vector<double> h(2 * half + 1);
            double sum = 0.0;
            for (int j = -half; j <= half; ++j) {
                const double t = static_cast<double>(j);
                const double sinc = j == 0 ? 0.84 : std::sin(pi * 0.84 * t) / (pi * t);
                const double w = 0.42 - 0.5 * std::cos(pi * (j + half) / half) + 0.08 * std::cos(2.0 * pi * (j + half) / half);
                h[static_cast<std::size_t>(j + half)] = sinc * w;
                sum += sinc * w;
            }
            Signal sig{nullptr, {}};
            static const char* names[] = {"noise +12 dB, < 20 kHz", "hits +12 dB, < 20 kHz", "pulses +12 dB, < 20 kHz"};
            sig.name = names[s - (full - 3)];
            for (const auto* side : {&signals[s].s.l, &signals[s].s.r}) {
                std::vector<float> y(side->size(), 0.0f);
                for (std::size_t i = 0; i < side->size(); ++i) {
                    double v = 0.0;
                    for (int j = -half; j <= half; ++j) {
                        const auto k = static_cast<std::ptrdiff_t>(i) - j;
                        if (k >= 0 && k < static_cast<std::ptrdiff_t>(side->size())) {
                            v += h[static_cast<std::size_t>(j + half)] / sum * (*side)[static_cast<std::size_t>(k)];
                        }
                    }
                    y[i] = static_cast<float>(v);
                }
                (side == &signals[s].s.l ? sig.s.l : sig.s.r) = std::move(y);
            }
            signals.push_back(std::move(sig));
        }
    }

    const float ceiling_db = -0.3f;
    const double ceiling = from_db(ceiling_db);
    double worst_tp_over = -100.0;      // band-limited (< 20 kHz at 48 kHz)
    double worst_tp_over_full = -100.0; // full-band noise, hits, pulses
    double worst_tp_over_tp_off = -100.0;
    for (const Signal& sig : signals) {
        const double input_tp = std::max(true_peak(sig.s.l), true_peak(sig.s.r));
        for (const bool tp : {true, false}) {
            for (const float look : {1.0f, 0.0f, 5.0f}) {
                auto lim = limiter(tp, look);
                Stereo out = sig.s;
                run(*lim, out);
                const double sp = std::max(sample_peak(out.l), sample_peak(out.r));
                INFO(sig.name << " tp " << tp << " look " << look);
                CHECK(sp <= ceiling); // always, by the clamp
                if (look == 0.0f || (!tp && look == 5.0f)) {
                    continue; // the sample peak only
                }
                const double tpk = std::max(true_peak(out.l), true_peak(out.r));
                const double over = db(tpk / ceiling);
                if (tp && look > 0.0f) {
                    const bool full_band =
                        std::strstr(sig.name, "<") == nullptr &&
                        (std::strstr(sig.name, "noise") != nullptr || std::strstr(sig.name, "hits") != nullptr ||
                         std::strstr(sig.name, "pulses") != nullptr);
                    (full_band ? worst_tp_over_full : worst_tp_over) =
                        std::max(full_band ? worst_tp_over_full : worst_tp_over, over);
                    std::printf("limiter %-30s TP on,  look %.0f ms: sample peak %+.3f dBFS, true peak %+.3f dBFS "
                                "(%+.3f dB over the ceiling), input TP %+.2f dBFS\n",
                                sig.name, static_cast<double>(look), db(sp), db(tpk), over,
                                db(input_tp));
                } else if (!tp && look > 0.0f) {
                    worst_tp_over_tp_off = std::max(worst_tp_over_tp_off, over);
                }
            }
        }
    }
    std::printf("limiter: worst true peak over the ceiling, TP on: band-limited %+.3f dB, full-band %+.3f dB; "
                "TP off: %+.3f dB\n",
                worst_tp_over, worst_tp_over_full, worst_tp_over_tp_off);
    // Content under 20 kHz: within 0.1 dB (the detector's 8x grid and the
    // reference's own). Energy between 20 and 24 kHz (full-band noise and
    // pulse trains, 20 dB over) reads low in a 32-tap interpolator: stated
    // in ADR, gated loosely here.
    CHECK(worst_tp_over <= 0.1);
    CHECK(worst_tp_over_full <= 1.5);
}

TEST_CASE("master limiter: the gain ramps over the lookahead and releases", "[master][limit]")
{
    // DC steps (the gain is out / in, frame by frame): 0.1, then 2.0 for
    // 100 ms, then 0.1 again.
    const float ceiling = from_db(-0.3);
    auto lim = limiter(true, 1.0f);
    const std::uint32_t d = lim->latency();
    REQUIRE(d == 48u + tp_half);
    const std::size_t n = 48000;
    Stereo in;
    for (std::size_t i = 0; i < n; ++i) {
        const float v = i >= 9600 && i < 14400 ? 2.0f : 0.1f;
        in.l.push_back(v);
        in.r.push_back(v);
    }
    Stereo out = in;
    run(*lim, out);
    std::vector<double> gain(n - d);
    for (std::size_t i = 0; i + d < n; ++i) {
        gain[i] = static_cast<double>(out.l[i + d]) / static_cast<double>(in.l[i]);
    }
    const double target = static_cast<double>(ceiling) / 2.0;
    // The ramp: down before the step, in straight frames, by the lookahead.
    // The step's own inter-sample overshoot (its sinc ringing, seen by True
    // Peak) takes it a little lower than ceiling / 2 around the edge.
    double largest_step = 0.0;
    double lowest = 1.0;
    for (std::size_t i = 9600 - 100; i < 9600 + 60; ++i) {
        largest_step = std::max(largest_step, gain[i] - gain[i + 1]);
        lowest = std::min(lowest, gain[i]);
    }
    CHECK(gain[9600] <= target * (1.0 + 1e-6));
    CHECK(gain[9600 - 49 - tp_half] == 1.0); // untouched before the window (48 + 1 frames, plus the TP span)
    const double expected_step = (1.0 - lowest) / 49.0;
    CHECK(largest_step <= expected_step * 1.05);
    CHECK(gain[12000] == Catch::Approx(target).epsilon(1e-5));
    CHECK(sample_peak(out.l) <= ceiling);
    // The release: from the lowest gain after the drop, 1 - 1/e of the way back.
    std::size_t from = 14400 - 100;
    for (std::size_t i = from; i < 14400 + 100; ++i) {
        from = gain[i] < gain[from] ? i : from;
    }
    const double back = gain[from] + (1.0 - gain[from]) * (1.0 - std::exp(-1.0));
    std::size_t at = from;
    while (at < gain.size() && gain[at] < back) {
        ++at;
    }
    const double release_ms = static_cast<double>(at - from) / rate * 1000.0;
    std::printf("limiter: 2.0 DC -> gain %.4f (%.2f dB; %.2f dB at the edges), ramp 49 frames (largest step %.5f, "
                "%.5f expected), release 50 ms: 63.2%% back after %.2f ms\n",
                target, db(target), db(lowest), largest_step, expected_step, release_ms);
    CHECK(release_ms > 49.5);
    CHECK(release_ms < 51.5);

    // A steady 1 kHz sine at +6 dBFS: a flat gain (no distortion) at the ceiling.
    auto lim2 = limiter(true, 1.0f);
    Stereo s;
    for (std::size_t i = 0; i < n; ++i) {
        const auto v = static_cast<float>(2.0 * std::sin(2.0 * pi * 1000.0 * static_cast<double>(i) / rate));
        s.l.push_back(v);
        s.r.push_back(v);
    }
    const Stereo sin_in = s;
    run(*lim2, s);
    double gmin = 2.0;
    double gmax = 0.0;
    for (std::size_t i = 24000; i + d < n; ++i) {
        if (std::fabs(sin_in.l[i]) > 0.5f) {
            const double g = static_cast<double>(s.l[i + d]) / static_cast<double>(sin_in.l[i]);
            gmin = std::min(gmin, g);
            gmax = std::max(gmax, g);
        }
    }
    std::printf("limiter: 1 kHz +6 dBFS steady: gain %.3f .. %.3f dB (ripple %.5f dB), peak %+.3f dBFS\n", db(gmin),
                db(gmax), db(gmax / gmin), db(sample_peak(std::vector<float>(s.l.begin() + 24000, s.l.end()))));
    CHECK(db(gmax / gmin) < 0.01);
}

TEST_CASE("master limiter: ON / OFF, Lookahead, True Peak and Ceiling changes don't click", "[master][limit]")
{
    // A 440 Hz sine at -6 dBFS; each change fades out and in over 5 ms.
    MasterLimiter lim;
    lim.prepare(rate);
    const double step_sine = 0.5 * 2.0 * pi * 440.0 / rate; // its own largest frame step
    double phase = 0.0;
    double largest = 0.0;
    float prev = 0.0f;
    bool started = false;
    std::vector<float> l(block);
    std::vector<float> r(block);
    std::vector<float> dry(block);
    auto blocks = [&](int count) {
        for (int b = 0; b < count; ++b) {
            for (std::uint32_t i = 0; i < block; ++i) {
                l[i] = static_cast<float>(0.5 * std::sin(phase));
                r[i] = l[i];
                dry[i] = l[i];
                phase += 2.0 * pi * 440.0 / rate;
            }
            lim.process(l.data(), r.data(), block);
            for (std::uint32_t i = 0; i < block; ++i) {
                if (started) {
                    largest = std::max(largest, static_cast<double>(std::fabs(l[i] - prev)));
                }
                prev = l[i];
                started = true;
            }
        }
    };
    blocks(20);
    lim.set_on(false);
    blocks(20);
    CHECK_FALSE(lim.running());
    CHECK(lim.latency() == 0u);
    blocks(1);
    CHECK(l == dry); // OFF: not run, no delay
    lim.set_on(true);
    blocks(20);
    CHECK(lim.latency() == 48u + tp_half);
    REQUIRE(lim.set_param(LimitParam::lookahead, 5.0f));
    blocks(20);
    CHECK(lim.latency() == 240u + tp_half);
    lim.set_true_peak(false);
    blocks(20);
    CHECK(lim.latency() == 240u);
    REQUIRE(lim.set_param(LimitParam::ceiling, -12.0f)); // under the sine: a reduction ramps in
    blocks(20);
    REQUIRE(lim.set_param(LimitParam::ceiling, -0.3f));
    blocks(40);
    std::printf("limiter changes (ON/OFF, Lookahead, TP, Ceiling) on a -6 dBFS 440 Hz sine: largest frame step %.5f "
                "(the sine's own %.5f)\n",
                largest, step_sine);
    CHECK(largest < step_sine * 1.15);
}

TEST_CASE("master compressor: the curve, measured on MAIN", "[master][comp]")
{
    // DC 0.6 (-4.44 dBFS) on track 0, its Level moving the input from -40
    // to 0 dBFS; LIMIT off so MAIN is the compressor's output.
    for (const float knee : {0.0f, 6.0f}) {
        auto engine = dc_engine(0.6f, [&](Engine& e) {
            e.set_master_limit_on(false);
            e.set_master_comp_on(true);
            REQUIRE(e.set_master_comp_param(CompParam::threshold, -20.0f));
            REQUIRE(e.set_master_comp_param(CompParam::ratio, 4.0f));
            REQUIRE(e.set_master_comp_param(CompParam::knee, knee));
            REQUIRE(e.set_master_comp_param(CompParam::attack, 1.0f));
            REQUIRE(e.set_master_comp_param(CompParam::release, 20.0f));
        });
        // The same engine with the compressor OFF: the input it sees.
        auto dry = dc_engine(0.6f, [&](Engine& e) { e.set_master_limit_on(false); });
        std::string line;
        for (const float in_db : {-40.0f, -23.0f, -21.0f, -20.0f, -19.0f, -17.0f, -10.0f, 0.0f}) {
            const float level = in_db - static_cast<float>(db(0.6));
            REQUIRE(engine->set_track_level(0, level));
            REQUIRE(dry->set_track_level(0, level));
            const Rendered out = render_blocks(*engine, 150); // 20 ms release x 20
            const double x = static_cast<double>(render_blocks(*dry, 60).left.back());
            REQUIRE(db(x) == Catch::Approx(in_db).margin(0.01));
            const double measured = db(static_cast<double>(out.left.back()) / x);
            const double expected = -static_cast<double>(pun::engine::comp_gain_reduction_db(in_db, -20.0f, 4.0f, knee));
            INFO("knee " << knee << " at " << in_db << " dBFS");
            CHECK(measured == Catch::Approx(expected).margin(0.002));
            char buf[64];
            std::snprintf(buf, sizeof buf, " %+.0f: %+.3f", static_cast<double>(in_db), measured);
            line += buf;
            if (in_db == 0.0f) {
                // The GR event on MAIN.
                REQUIRE_FALSE(out.comp_gr.empty());
                CHECK(out.comp_gr.back().channel == MeterEvent::main_channel);
                CHECK(out.comp_gr.back().right == Catch::Approx(-expected).margin(0.01));
            }
        }
        std::printf("master comp, T -20, R 4, knee %.0f dB, gain at the input level (dBFS):%s\n",
                    static_cast<double>(knee), line.c_str());
    }

    // AUTO makeup: a held 0 dBFS comes back at 0 dBFS (into the limiter).
    auto engine = dc_engine(0.6f, [&](Engine& e) {
        e.set_master_limit_on(false);
        e.set_master_comp_on(true);
        e.set_master_comp_auto_makeup(true);
        REQUIRE(e.set_master_comp_param(CompParam::threshold, -20.0f));
        REQUIRE(e.set_master_comp_param(CompParam::knee, 0.0f));
    });
    REQUIRE(engine->set_track_level(0, static_cast<float>(-db(0.6))));
    const Rendered out = render_blocks(*engine, 200);
    CHECK(db(static_cast<double>(out.left.back())) == Catch::Approx(0.0).margin(0.002));
    CHECK(engine->master_comp().makeup_applied_db == Catch::Approx(15.0f));
}

TEST_CASE("master fader: the cut after the limiter; MAIN's meter after it", "[master]")
{
    // DC 0.8 x Level +6 dB: 1.6 into the limiter, the ceiling out.
    auto engine = dc_engine(0.8f, [](Engine& e) { REQUIRE(e.set_track_level(0, 6.0f)); });
    const float ceiling = from_db(-0.3);
    Rendered out = render_blocks(*engine, 100);
    CHECK(out.left.back() == Catch::Approx(ceiling).epsilon(1e-5));
    CHECK(sample_peak(out.left) <= ceiling);
    REQUIRE_FALSE(out.main.empty());
    CHECK(out.main.back().left == Catch::Approx(ceiling).epsilon(1e-5));
    CHECK_FALSE(engine->master_clip());

    CHECK(engine->set_master_level_db(9.0f)); // up to +6 (ADR 0372)
    CHECK(engine->master_level_db() == 6.0f);
    CHECK_FALSE(engine->set_master_level_db(std::numeric_limits<float>::quiet_NaN()));
    CHECK(engine->master_level_db() == 6.0f);
    REQUIRE(engine->set_master_level_db(-6.0f));
    out = render_blocks(*engine, 30);
    CHECK(out.left.back() == Catch::Approx(ceiling * pun::engine::level_gain(-6.0f)).epsilon(1e-5));
    CHECK(out.main.back().left == Catch::Approx(ceiling * pun::engine::level_gain(-6.0f)).epsilon(1e-5));
    double largest = 0.0;
    for (std::size_t i = 1; i < out.left.size(); ++i) {
        largest = std::max(largest, static_cast<double>(std::fabs(out.left[i] - out.left[i - 1])));
    }
    CHECK(largest < 0.01); // ramped over 20 ms
    REQUIRE(engine->set_master_level_db(-std::numeric_limits<float>::infinity()));
    out = render_blocks(*engine, 30);
    CHECK(out.left.back() == 0.0f);
    CHECK(out.right.back() == 0.0f);
}

TEST_CASE("master level above 0 dB: +6 dB measured with LIMIT off, settled from prepare", "[master]")
{
    // ADR 0372, 0376. DC 0.25 x master +6 dB: 0.25 x 1.995 out, from the
    // first frame (prepare settles the boost and the fader alike).
    auto engine = dc_engine(0.25f, [](Engine& e) {
        e.set_master_limit_on(false);
        REQUIRE(e.set_master_level_db(6.0f));
    });
    const float want = 0.25f * pun::engine::level_gain(6.0f);
    CHECK(pun::engine::level_gain(6.0f) == Catch::Approx(from_db(6.0)).epsilon(1e-6));
    Rendered out = render_blocks(*engine, 20);
    CHECK(sample_peak(out.left) <= want * (1.0f + 1e-6f)); // no burst from the fader settling
    for (std::size_t i = 64; i < out.left.size(); ++i) {
        INFO("frame " << i);
        REQUIRE(out.left[i] == Catch::Approx(want).epsilon(1e-6));
        REQUIRE(out.right[i] == Catch::Approx(want).epsilon(1e-6));
    }
    REQUIRE_FALSE(out.main.empty());
    CHECK(out.main.back().left == Catch::Approx(want).epsilon(1e-6)); // MAIN's meter sees the boost
    std::printf("master +6 dB, LIMIT off: DC 0.25 -> %.5f (%.3f dB)\n", static_cast<double>(out.left.back()),
                db(static_cast<double>(out.left.back()) / 0.25));

    // Down to -6 and back up to +4.5: ramped, no jump, through 0 dB.
    REQUIRE(engine->set_master_level_db(-6.0f));
    out = render_blocks(*engine, 30);
    CHECK(out.left.back() == Catch::Approx(0.25f * pun::engine::level_gain(-6.0f)).epsilon(1e-5));
    REQUIRE(engine->set_master_level_db(4.5f));
    Rendered up = render_blocks(*engine, 30);
    CHECK(up.left.back() == Catch::Approx(0.25f * pun::engine::level_gain(4.5f)).epsilon(1e-5));
    append(out, up);
    double largest = 0.0;
    for (std::size_t i = 1; i < out.left.size(); ++i) {
        largest = std::max(largest, static_cast<double>(std::fabs(out.left[i] - out.left[i - 1])));
    }
    CHECK(largest < 0.005); // ramped over 20 ms
    CHECK(engine->master_clip() == false);
}

TEST_CASE("master level above 0 dB: with LIMIT on the ceiling holds at +6", "[master][limit]")
{
    // ADR 0376: the boost goes into the LIMIT. DC 0.8 at 0 dB is under the
    // ceiling; at +6 dB it is 1.6 into it, and the ceiling comes out.
    auto engine = dc_engine(0.8f, [](Engine&) {});
    const float ceiling = from_db(-0.3);
    Rendered out = render_blocks(*engine, 50);
    CHECK(out.left.back() == Catch::Approx(0.8f).epsilon(1e-5));
    REQUIRE(engine->set_master_level_db(6.0f));
    Rendered loud = render_blocks(*engine, 100);
    CHECK(sample_peak(loud.left) <= ceiling);
    CHECK(sample_peak(loud.right) <= ceiling);
    CHECK(loud.left.back() == Catch::Approx(ceiling).epsilon(1e-5));
    REQUIRE_FALSE(loud.limit_gr.empty());
    const double gr = db(0.8 * pun::engine::level_gain(6.0f) / ceiling);
    CHECK(loud.limit_gr.back().left == Catch::Approx(gr).margin(0.01));
    CHECK_FALSE(engine->master_clip());

    // A loud sine (-3 dBFS at 0 dB, +3 dBFS after the boost): the true peak
    // stays at the ceiling too.
    auto sine_engine = std::make_unique<Engine>(manual_config());
    REQUIRE(sine_engine->set_master_level_db(6.0f));
    sine_engine->prepare(rate, block);
    sine_engine->publish(0, pun::test::sampler_snapshot(pun::test::sine_sample(997.0, rate, 10.0, from_db(-3.0)), 60,
                                                        pun::test::instant_envelope()));
    REQUIRE(sine_engine->push_command(Command::make_note_on(60, 1.0f, 0, 0)));
    const Rendered s = render_blocks(*sine_engine, 150);
    CHECK(sample_peak(s.left) <= ceiling);
    const double tp = true_peak(s.left);
    CHECK(db(tp) <= -0.3 + 0.1);
    CHECK_FALSE(sine_engine->master_clip());
    std::printf("master +6 dB into LIMIT (ceiling -0.3): DC 0.8 GR %.3f dB, sine true peak %.3f dBTP\n", gr, db(tp));
}

TEST_CASE("master CLIP latches above 0 dBFS until cleared; never with LIMIT on", "[master][clip]")
{
    // LIMIT off: DC 0.6 x +6 dB = 1.2 is over.
    auto engine = dc_engine(0.6f, [](Engine& e) { e.set_master_limit_on(false); });
    Rendered out = render_blocks(*engine, 50);
    CHECK_FALSE(engine->master_clip());
    CHECK(out.clip.empty());
    REQUIRE(engine->set_track_level(0, 6.0f));
    out = render_blocks(*engine, 50);
    CHECK(engine->master_clip());
    REQUIRE(out.clip.size() == 1u); // one event, in the window it latched
    CHECK(out.clip[0].left > 1.0f);
    CHECK(out.clip[0].channel == MeterEvent::main_channel);
    REQUIRE(engine->set_track_level(0, 0.0f));
    out = render_blocks(*engine, 50);
    CHECK(engine->master_clip()); // stays lit
    CHECK(out.clip.empty());
    engine->clear_master_clip();
    CHECK_FALSE(engine->master_clip());
    out = render_blocks(*engine, 50);
    CHECK_FALSE(engine->master_clip());
    CHECK(out.clip.empty());
    REQUIRE(engine->set_track_level(0, 6.0f));
    out = render_blocks(*engine, 50);
    CHECK(engine->master_clip());
    CHECK(out.clip.size() == 1u);

    // The master fader can cut it under 0 dBFS: no clip.
    engine->clear_master_clip();
    REQUIRE(engine->set_master_level_db(-3.0f));
    (void)render_blocks(*engine, 20); // the ramp (may still be over)
    engine->clear_master_clip();
    out = render_blocks(*engine, 50);
    CHECK_FALSE(engine->master_clip());

    // LIMIT on (the default): the same +6 dB never clips; a GR event.
    auto limited = dc_engine(0.6f, [](Engine& e) { REQUIRE(e.set_track_level(0, 6.0f)); });
    out = render_blocks(*limited, 100);
    CHECK_FALSE(limited->master_clip());
    CHECK(out.clip.empty());
    CHECK(sample_peak(out.left) <= from_db(-0.3));
    REQUIRE_FALSE(out.limit_gr.empty());
    const double gr = db(0.6 * pun::engine::level_gain(6.0f) / from_db(-0.3));
    CHECK(out.limit_gr.back().left == Catch::Approx(gr).margin(0.01));
    CHECK(out.limit_gr.back().right == Catch::Approx(gr).margin(0.01));
    CHECK(out.limit_gr.back().channel == MeterEvent::main_channel);
    // Quiet again: one 0 / 0, then none.
    REQUIRE(limited->set_track_level(0, -12.0f));
    out = render_blocks(*limited, 200);
    REQUIRE_FALSE(out.limit_gr.empty());
    CHECK(out.limit_gr.back().left == 0.0f);
    CHECK(std::count_if(out.limit_gr.begin(), out.limit_gr.end(),
                        [](const MeterEvent& m) { return m.left == 0.0f; }) == 1);
    std::printf("limiter GR event at 1.2 into a -0.3 dBFS ceiling: %.3f dB (expected %.3f)\n", gr, gr);
}

TEST_CASE("master chain: COMP, LIMIT and the fader don't allocate or lock on the audio thread",
          "[master][engine][realtime][rt-guard]")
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
        }
        engine.set_master_comp_on(true);
        for (int round = 0; round < 80; ++round) {
            const auto k = static_cast<std::size_t>(round * 7);
            (void)engine.set_master_comp_param(CompParam::threshold, -static_cast<float>(k % 60));
            (void)engine.set_master_comp_param(CompParam::ratio, 1.0f + static_cast<float>(k % 20));
            (void)engine.set_master_comp_auto_makeup(k % 3 == 0);
            (void)engine.set_master_limit_param(LimitParam::ceiling, -static_cast<float>(k % 12));
            (void)engine.set_master_limit_param(LimitParam::release, 1.0f + static_cast<float>(k % 500));
            if (round % 9 == 0) {
                (void)engine.set_master_limit_param(LimitParam::lookahead, static_cast<float>(k % 6));
            }
            if (round % 13 == 0) {
                engine.set_master_limit_true_peak(!engine.master_limit().true_peak);
            }
            if (round % 17 == 0) {
                engine.set_master_limit_on(!engine.master_limit().on);
            }
            (void)engine.set_master_level_db(6.0f - static_cast<float>(k % 36)); // the boost too (ADR 0372)
            engine.clear_master_clip();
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
