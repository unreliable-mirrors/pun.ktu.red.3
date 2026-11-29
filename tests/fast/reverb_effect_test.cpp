// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// REVERB as a TRACK FX (issue #218, ADR 0245): the return reverb's network
// (ADR 0091) in a slot. Registration and defaults (Mix 25%), lines sized for
// the rate in use, the same sound as the return (RT60), Freeze, Width, the
// tail and the chain resting after it, Tail on Stop, PANIC HOLD, the Mix as
// dry / wet, a move's state copy, and the audio-thread guard.

#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/effect.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/fx_chain.hpp>
#include <pun/engine/reverb_network.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <memory>
#include <string>
#include <utility>
#include <vector>

using pun::engine::Command;
using pun::engine::EffectParams;
using pun::engine::EffectTime;
using pun::engine::EffectType;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::Event;
using pun::engine::FxChain;
using pun::engine::FxScratch;
using pun::engine::ReverbNetwork;
using pun::engine::ReverbParam;
using pun::engine::TransportAction;
using R = pun::engine::ReverbEffect;

namespace {

constexpr double rate = 48000.0;
constexpr std::uint32_t block = 128;

struct Stereo {
    std::vector<float> left;
    std::vector<float> right;
};

Stereo silence(std::size_t frames)
{
    return {std::vector<float>(frames, 0.0f), std::vector<float>(frames, 0.0f)};
}

Stereo noise(std::size_t frames, float amplitude, std::uint32_t seed = 1)
{
    Stereo s = silence(frames);
    std::uint32_t x = seed;
    const auto next = [&x, amplitude] {
        x = x * 1664525u + 1013904223u;
        return amplitude * (static_cast<float>(x >> 8) / 8388608.0f - 1.0f);
    };
    for (std::size_t i = 0; i < frames; ++i) {
        s.left[i] = next();
        s.right[i] = next();
    }
    return s;
}

EffectParams params(std::initializer_list<std::pair<std::size_t, float>> values)
{
    EffectParams p = pun::engine::default_effect_params(EffectType::reverb);
    for (const auto& [index, v] : values) {
        p.values[index] = v;
    }
    return p;
}

std::unique_ptr<R> reverb(const EffectParams& p, double at_rate = rate)
{
    auto e = std::make_unique<R>();
    e->prepare(at_rate, block);
    e->set_params(p);
    return e;
}

// The effect alone, block by block; `each` runs before every block (frame).
template <typename Each>
void run(R& e, Stereo& s, Each each)
{
    for (std::size_t at = 0; at < s.left.size(); at += block) {
        each(at);
        const auto n = static_cast<std::uint32_t>(std::min<std::size_t>(block, s.left.size() - at));
        e.process(s.left.data() + at, s.right.data() + at, n);
    }
}

void run(R& e, Stereo& s)
{
    run(e, s, [](std::size_t) {});
}

double rms(const std::vector<float>& x, std::size_t from, std::size_t to)
{
    double sum = 0.0;
    for (std::size_t i = from; i < to; ++i) {
        sum += static_cast<double>(x[i]) * x[i];
    }
    return std::sqrt(sum / static_cast<double>(to - from));
}

// RT60 from an impulse response (both sides): Schroeder's backward
// integration, the slope from -5 to -35 dB (T30), x 2.
double rt60(const Stereo& ir)
{
    const std::size_t n = ir.left.size();
    std::vector<double> edc(n + 1, 0.0);
    for (std::size_t i = n; i-- > 0;) {
        edc[i] = edc[i + 1] + static_cast<double>(ir.left[i]) * ir.left[i] +
                 static_cast<double>(ir.right[i]) * ir.right[i];
    }
    const double total = edc[0];
    std::size_t t5 = 0;
    std::size_t t35 = 0;
    for (std::size_t i = 0; i < n; ++i) {
        const double db = 10.0 * std::log10(edc[i] / total);
        if (t5 == 0 && db <= -5.0) {
            t5 = i;
        }
        if (db <= -35.0) {
            t35 = i;
            break;
        }
    }
    REQUIRE(t35 > t5);
    return 2.0 * static_cast<double>(t35 - t5) / rate;
}

// A chain on one track: the REVERB in slot 0 at `mix`, the transport per
// block from `playing_at(frame)`; `each` before every block. Returns what
// process() said per block.
struct Chain {
    FxChain chain{16, 0};
    FxScratch scratch;

    explicit Chain(float mix, const EffectParams& p = params({}))
    {
        scratch.prepare(block);
        chain.prepare(rate, block, 960);
        REQUIRE(chain.set(0, EffectType::reverb));
        REQUIRE(chain.set_mix(0, mix));
        for (std::size_t i = 0; i < pun::engine::effect_param_count; ++i) {
            REQUIRE(chain.set_param(0, i, p.values[i]));
        }
    }

    template <typename Playing, typename Each>
    std::vector<bool> run(Stereo& s, Playing playing_at, Each each)
    {
        std::vector<bool> alive;
        for (std::size_t at = 0; at < s.left.size(); at += block) {
            each(at);
            const auto n = static_cast<std::uint32_t>(std::min<std::size_t>(block, s.left.size() - at));
            bool has = false;
            for (std::uint32_t i = 0; i < n && !has; ++i) {
                has = s.left[at + i] != 0.0f || s.right[at + i] != 0.0f;
            }
            const EffectTime time{0.0, 0.0, playing_at(at)};
            alive.push_back(chain.process(s.left.data() + at, s.right.data() + at, n, has, scratch, time));
        }
        return alive;
    }

    std::vector<bool> run(Stereo& s)
    {
        return run(s, [](std::size_t) { return false; }, [](std::size_t) {});
    }

    [[nodiscard]] const R& effect() const { return static_cast<const R&>(*chain.unit(0)->instance[0]); }
};

EngineConfig manual_config()
{
    EngineConfig config = pun::test::manual_pitch_cache({}, 12);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    return config;
}

// MAIN's left side, block by block.
void render(Engine& engine, std::vector<float>& out, std::size_t blocks)
{
    std::vector<float> l(block);
    std::vector<float> r(block);
    for (std::size_t b = 0; b < blocks; ++b) {
        std::fill(l.begin(), l.end(), 0.0f);
        std::fill(r.begin(), r.end(), 0.0f);
        float* outputs[] = {l.data(), r.data()};
        engine.render(outputs, 2, block);
        out.insert(out.end(), l.begin(), l.end());
        Event e{};
        while (engine.pop_event(e)) {
        }
    }
}

// An engine with a 0.2 s sine on track 0 and a REVERB at Mix 1 in its slot 0.
std::unique_ptr<Engine> reverb_engine(float tail_on_stop)
{
    auto engine = std::make_unique<Engine>(manual_config());
    engine->prepare(rate, block);
    engine->publish(0, pun::test::sampler_snapshot(pun::test::sine_sample(440.0, rate, 0.2, 0.5), 60,
                                                   pun::test::instant_envelope()));
    REQUIRE(engine->set_track_fx(0, 0, EffectType::reverb));
    REQUIRE(engine->set_track_fx_mix(0, 0, 1.0f));
    REQUIRE(engine->set_track_fx_param(0, 0, R::decay, 4.0f));
    REQUIRE(engine->set_track_fx_param(0, 0, R::tail_on_stop, tail_on_stop));
    return engine;
}

bool all_zero(const std::vector<float>& x, std::size_t from, std::size_t to)
{
    return std::all_of(x.begin() + static_cast<std::ptrdiff_t>(from), x.begin() + static_cast<std::ptrdiff_t>(to),
                       [](float v) { return v == 0.0f; });
}

} // namespace

TEST_CASE("reverb fx: registration, names, defaults, Mix 25% and modulation", "[fx][reverb]")
{
    CHECK(pun::engine::valid_effect_type(EffectType::reverb));
    CHECK(static_cast<int>(EffectType::reverb) == 9);
    CHECK(std::string(pun::engine::effect_type_name(EffectType::reverb)) == "REVERB");
    CHECK(pun::engine::make_effect(EffectType::reverb) != nullptr);

    // The return's parameters, in ReverbParam's order, with its defaults.
    const auto d = pun::engine::default_effect_params(EffectType::reverb).values;
    CHECK(d[R::size] == 0.5f);
    CHECK(d[R::decay] == 2.0f);
    CHECK(d[R::pre_delay] == 10.0f);
    CHECK(d[R::damp] == 0.4f);
    CHECK(d[R::width] == 1.0f);
    CHECK(d[R::freeze] == 0.0f);
    CHECK(d[R::tail_on_stop] == 1.0f);
    CHECK(d[7] == 0.0f);
    for (std::size_t i = 0; i < R::param_count; ++i) {
        CHECK(d[i] == pun::engine::reverb_param_info(static_cast<ReverbParam>(i)).def);
    }

    // A new slot's Mix: 25% for a REVERB, 100% for the others.
    CHECK(pun::engine::default_effect_mix(EffectType::reverb) == 0.25f);
    CHECK(pun::engine::default_effect_mix(EffectType::lofi) == 1.0f);
    CHECK(pun::engine::default_effect_mix(EffectType::tremolo) == 1.0f);
    FxChain chain(16, 0);
    chain.prepare(rate, block, 960);
    REQUIRE(chain.set(2, EffectType::reverb));
    REQUIRE(chain.set(3, EffectType::distortion));
    CHECK(chain.status().slots[2].mix == 0.25f);
    CHECK(chain.status().slots[3].mix == 1.0f);
    REQUIRE(chain.duplicate(2));
    CHECK(chain.status().slots[3].type == EffectType::reverb);
    CHECK(chain.status().slots[3].mix == 0.25f);

    // Modulation (ADR 0143): the return's ranges; the switches are not.
    const auto* size = pun::engine::effect_mod_spec(EffectType::reverb, R::size);
    const auto* decay = pun::engine::effect_mod_spec(EffectType::reverb, R::decay);
    const auto* pre = pun::engine::effect_mod_spec(EffectType::reverb, R::pre_delay);
    REQUIRE(size != nullptr);
    REQUIRE(decay != nullptr);
    REQUIRE(pre != nullptr);
    CHECK(size->min == 0.0f);
    CHECK(size->max == 1.0f);
    CHECK(decay->min == 0.2f);
    CHECK(decay->max == 20.0f);
    CHECK(decay->curve == pun::engine::ModCurve::log);
    CHECK(pre->max == 200.0f);
    CHECK(pun::engine::effect_mod_spec(EffectType::reverb, R::damp) != nullptr);
    CHECK(pun::engine::effect_mod_spec(EffectType::reverb, R::width) != nullptr);
    CHECK(pun::engine::effect_mod_spec(EffectType::reverb, R::freeze) == nullptr);
    CHECK(pun::engine::effect_mod_spec(EffectType::reverb, R::tail_on_stop) == nullptr);
    CHECK(pun::engine::effect_mod_spec(EffectType::reverb, 7) == nullptr);

    // Clamped as the return's; NaN keeps the value.
    auto e = reverb(params({{R::decay, 100.0f}, {R::freeze, 0.7f}}));
    CHECK(e->network().param(ReverbParam::decay) == 20.0f);
    CHECK(e->network().param(ReverbParam::freeze) == 1.0f);
    e->set_params(params({{R::size, std::numeric_limits<float>::quiet_NaN()}, {R::freeze, 0.0f}}));
    CHECK(e->network().param(ReverbParam::size) == 0.5f);
    CHECK(e->network().param(ReverbParam::freeze) == 0.0f);
}

TEST_CASE("reverb fx: lines for the rate in use, made off the audio thread; an empty slot holds none",
          "[fx][reverb]")
{
    // Unprepared (as make_effect leaves it): no buffers yet.
    R bare;
    CHECK(bare.network().buffer_bytes() == 0);
    const auto bytes = [](std::size_t line, std::size_t pre) {
        return (16 * (line + ReverbNetwork::line_pad) + 2 * pre) * sizeof(float);
    };
    // A power of two above 100 ms per line and above 200 ms of pre-delay.
    CHECK(reverb(params({}), 44100.0)->network().buffer_bytes() == bytes(8192, 16384));
    CHECK(reverb(params({}), 48000.0)->network().buffer_bytes() == bytes(8192, 16384)); // 656 KB
    CHECK(reverb(params({}), 96000.0)->network().buffer_bytes() == bytes(16384, 32768));
    CHECK(reverb(params({}), 192000.0)->network().buffer_bytes() == bytes(32768, 65536));
    // The return keeps its 192 kHz buffers.
    ReverbNetwork ret;
    ret.prepare(rate);
    CHECK(ret.buffer_bytes() == bytes(32768, 65536));

    // The lines at their lengths for the rate, Size 1 too (the longest fits).
    for (const double sr : {44100.0, 48000.0, 96000.0}) {
        auto e = reverb(params({{R::size, 1.0f}}), sr);
        Stereo quiet = silence(block);
        run(*e, quiet); // takes its settings
        std::array<std::uint32_t, ReverbNetwork::line_count> n{};
        ReverbNetwork::line_lengths(1.0, sr, n);
        for (std::size_t i = 0; i < ReverbNetwork::line_count; ++i) {
            CHECK(e->network().line_target(i) == static_cast<double>(n[i]));
        }
    }

    // In a chain: the unit's two instances are prepared when it is made (the
    // control side); an empty slot has no unit at all.
    FxChain chain(16, 0);
    chain.prepare(rate, block, 960);
    CHECK(chain.unit(0) == nullptr);
    REQUIRE(chain.set(0, EffectType::reverb));
    const auto u = chain.unit(0);
    REQUIRE(u != nullptr);
    CHECK(static_cast<const R&>(*u->instance[0]).network().buffer_bytes() == bytes(8192, 16384));
    CHECK(static_cast<const R&>(*u->instance[1]).network().buffer_bytes() == bytes(8192, 16384));
    CHECK(chain.unit(1) == nullptr);
}

TEST_CASE("reverb fx: the return's sound; RT60 follows Decay (measured)", "[fx][reverb]")
{
    for (const float decay : {0.5f, 1.0f, 2.0f, 4.0f}) {
        const auto seconds = static_cast<std::size_t>((0.7 * decay + 0.5) * rate);
        // The effect, sized for 48 kHz.
        auto e = reverb(params({{R::decay, decay}, {R::damp, 0.0f}, {R::pre_delay, 0.0f}}));
        Stereo ir = silence(seconds);
        ir.left[0] = 1.0f;
        ir.right[0] = 1.0f;
        run(*e, ir);
        // The return, sized for 192 kHz: the same network, the same samples.
        ReverbNetwork ret;
        REQUIRE(ret.set_param(ReverbParam::decay, decay));
        REQUIRE(ret.set_param(ReverbParam::damp, 0.0f));
        REQUIRE(ret.set_param(ReverbParam::pre_delay, 0.0f));
        ret.prepare(rate);
        Stereo ref = silence(seconds);
        ref.left[0] = 1.0f;
        ref.right[0] = 1.0f;
        for (std::size_t at = 0; at < seconds; at += block) {
            const auto n = static_cast<std::uint32_t>(std::min<std::size_t>(block, seconds - at));
            (void)ret.process(ref.left.data() + at, ref.right.data() + at, n, true, false);
        }
        float worst = 0.0f;
        for (std::size_t i = 0; i < seconds; ++i) {
            worst = std::max({worst, std::abs(ir.left[i] - ref.left[i]), std::abs(ir.right[i] - ref.right[i])});
        }
        CHECK(worst < 1e-6f); // bit for bit while it runs; it goes idle under -120 dBFS
        const double t = rt60(ir);
        INFO("Decay " << decay << " s: RT60 " << t << " s");
        CHECK(t == Catch::Approx(decay).epsilon(0.1));
    }
}

TEST_CASE("reverb fx: Freeze holds the tail; the chain keeps running it", "[fx][reverb]")
{
    Chain c(1.0f, params({{R::decay, 1.0f}}));
    // Noise for 1 s, then silence; frozen from 0.9 s to 5 s.
    Stereo s = noise(48000 * 7, 0.5f, 7);
    std::fill(s.left.begin() + 48000, s.left.end(), 0.0f);
    std::fill(s.right.begin() + 48000, s.right.end(), 0.0f);
    const auto alive = c.run(s, [](std::size_t) { return false; }, [&c](std::size_t at) {
        (void)c.chain.set_param(0, R::freeze, at >= 43200 && at < 48000 * 5 ? 1.0f : 0.0f);
    });
    const double first = rms(s.left, 48000 * 2, 48000 * 3);
    REQUIRE(first > 0.02);
    for (std::size_t t = 3; t < 5; ++t) {
        const double v = rms(s.left, 48000 * t, 48000 * (t + 1));
        INFO("second " << t << ": " << v << " against " << first);
        CHECK(std::abs(20.0 * std::log10(v / first)) < 0.3);
    }
    // Every block of the hold ran (a silent bus, an endless tail).
    for (std::size_t b = 48000 / block; b < 48000 * 5 / block; ++b) {
        REQUIRE(alive[b]);
    }
    // Unfrozen at 5 s, Decay 1 s: -60 dB a second.
    CHECK(rms(s.left, 48000 * 6, 48000 * 7) < first * 0.01);
}

TEST_CASE("reverb fx: Width 0 is mono; 1 is a decorrelated stereo", "[fx][reverb]")
{
    for (const float width : {0.0f, 1.0f}) {
        auto e = reverb(params({{R::width, width}}));
        Stereo s = noise(96000, 0.5f);
        std::fill(s.right.begin(), s.right.end(), 0.0f); // left only in
        std::fill(s.left.begin() + 24000, s.left.end(), 0.0f);
        run(*e, s);
        if (width == 0.0f) {
            CHECK(s.left == s.right);
            CHECK(rms(s.left, 24000, 48000) > 0.01);
        } else {
            double lr = 0.0;
            double ll = 0.0;
            double rr = 0.0;
            for (std::size_t i = 24000; i < 72000; ++i) {
                lr += static_cast<double>(s.left[i]) * s.right[i];
                ll += static_cast<double>(s.left[i]) * s.left[i];
                rr += static_cast<double>(s.right[i]) * s.right[i];
            }
            CHECK(std::abs(lr / std::sqrt(ll * rr)) < 0.3);
            CHECK(rms(s.right, 24000, 48000) > 0.3 * rms(s.left, 24000, 48000));
        }
    }
}

TEST_CASE("reverb fx: the tail rings on after the input stops; idle, the chain rests", "[fx][reverb]")
{
    Chain c(1.0f, params({{R::decay, 1.0f}}));
    Stereo s = noise(48000 * 4, 0.5f);
    std::fill(s.left.begin() + 9600, s.left.end(), 0.0f); // 200 ms of input
    std::fill(s.right.begin() + 9600, s.right.end(), 0.0f);
    const auto alive = c.run(s);
    // Sounding long after the input: 0.5 s and 1 s after it.
    CHECK(rms(s.left, 33600, 38400) > 1e-3);
    CHECK(rms(s.left, 57600, 62400) > 1e-5);
    CHECK(alive[57600 / block]);
    // Gone idle (-120 dBFS, Decay 1 s: about 2 s): the chain rests, silence out.
    CHECK_FALSE(alive.back());
    CHECK(c.effect().tail_frames() == 0);
    CHECK(c.effect().network().idle());
    std::size_t rest = 0;
    while (rest < alive.size() && alive[alive.size() - 1 - rest] == false) {
        ++rest;
    }
    INFO("rested for the last " << rest << " blocks");
    CHECK(rest > 48000 / block / 2);
    CHECK(all_zero(s.left, s.left.size() - rest * block, s.left.size()));

    // Input wakes it: it reverberates again.
    Stereo again = noise(48000, 0.5f, 5);
    std::fill(again.left.begin() + 4800, again.left.end(), 0.0f);
    std::fill(again.right.begin() + 4800, again.right.end(), 0.0f);
    (void)c.run(again);
    CHECK(rms(again.left, 9600, 14400) > 1e-3);
}

TEST_CASE("reverb fx: Tail on Stop", "[fx][reverb]")
{
    // 200 ms of input, the transport stopping at frame 24064 (a block
    // boundary), a click played at 2 s.
    const auto stop_run = [](float tail) {
        Chain c(1.0f, params({{R::decay, 4.0f}, {R::tail_on_stop, tail}}));
        Stereo s = noise(48000 * 3, 0.5f);
        std::fill(s.left.begin() + 9600, s.left.end(), 0.0f);
        std::fill(s.right.begin() + 9600, s.right.end(), 0.0f);
        s.left[96000] = 0.5f;
        (void)c.run(s, [](std::size_t at) { return at < 24064; }, [](std::size_t) {});
        return s;
    };
    SECTION("on: the tail rings on")
    {
        const Stereo s = stop_run(1.0f);
        CHECK(rms(s.left, 48000, 60000) > 0.01);
    }
    SECTION("off: faded out over 10 ms, forgotten; what is played after the stop reverberates")
    {
        const Stereo s = stop_run(0.0f);
        CHECK(rms(s.left, 20000, 24000) > 0.03);
        CHECK(all_zero(s.left, 24064 + 480, 96000));
        CHECK(all_zero(s.right, 24064 + 480, 96000));
        CHECK(rms(s.left, 96000, 96000 + 24000) > 0.001);
    }
    SECTION("off: a stop while the chain rests clears nothing played later")
    {
        Chain c(1.0f, params({{R::decay, 0.5f}, {R::tail_on_stop, 0.0f}}));
        // Idle and resting while playing; the transport stops at 2 s; input at 3 s.
        Stereo s = silence(48000 * 4);
        s.left[1000] = 0.5f;
        s.left[48000 * 3] = 0.5f;
        const auto alive = c.run(s, [](std::size_t at) { return at < 96000; }, [](std::size_t) {});
        REQUIRE_FALSE(alive[96000 / block - 1]); // resting when it stopped
        CHECK(rms(s.left, 48000 * 3, 48000 * 3 + 9600) > 1e-3);
    }
    SECTION("in the engine: the transport's stop clears it")
    {
        for (const float tail : {1.0f, 0.0f}) {
            auto engine = reverb_engine(tail);
            REQUIRE(engine->push_command(Command::make_transport(TransportAction::start, 0, false)));
            std::vector<float> out;
            render(*engine, out, 10);
            REQUIRE(engine->push_command(Command::make_note_on(60, 1.0f, 0, 0)));
            render(*engine, out, 375); // 1 s: the 0.2 s note and its tail
            CHECK(rms(out, out.size() - 4800, out.size()) > 1e-3);
            REQUIRE(engine->push_command(Command::make_transport(TransportAction::stop)));
            const std::size_t stop = out.size();
            render(*engine, out, 375);
            INFO("Tail on Stop " << tail);
            if (tail == 1.0f) {
                CHECK(rms(out, stop + 4800, stop + 9600) > 1e-3);
            } else {
                CHECK(all_zero(out, stop + 4800, out.size()));
            }
        }
    }
}

TEST_CASE("reverb fx: PANIC HOLD clears the tail; it reverberates again after", "[fx][reverb][engine]")
{
    auto engine = reverb_engine(1.0f);
    REQUIRE(engine->set_track_fx_param(0, 0, R::decay, 20.0f));
    std::vector<float> out;
    REQUIRE(engine->push_command(Command::make_note_on(60, 1.0f, 0, 0)));
    render(*engine, out, 375); // the note (0.2 s) and 0.8 s of its tail
    CHECK(rms(out, out.size() - 4800, out.size()) > 1e-3);
    REQUIRE(engine->panic(true));
    const std::size_t hold = out.size();
    render(*engine, out, 375);
    CHECK_FALSE(engine->panic_holding());
    // Faded out over 10 ms, a silent block, every effect reset: silence from
    // then on (Decay 20 s would ring for a minute).
    CHECK(all_zero(out, hold + 2400, out.size()));
    // A note after it reverberates.
    REQUIRE(engine->push_command(Command::make_note_on(60, 1.0f, 0, 0)));
    const std::size_t again = out.size();
    render(*engine, out, 375);
    CHECK(rms(out, again + 24000, again + 28800) > 1e-3);
}

TEST_CASE("reverb fx: the slot's Mix is the dry / wet", "[fx][reverb]")
{
    const Stereo in = noise(48000, 0.5f, 3);
    SECTION("25% (the default): 0.75 of the dry before the first reflection, and the tail at 0.25")
    {
        Chain c(0.25f);
        Stereo s = in;
        (void)c.run(s);
        const auto first = static_cast<std::size_t>(480 + c.effect().network().line_length(0)); // Pre 10 ms
        for (std::size_t i = 0; i < first; ++i) {
            REQUIRE(s.left[i] == Catch::Approx(0.75f * in.left[i]).margin(1e-7));
            REQUIRE(s.right[i] == Catch::Approx(0.75f * in.right[i]).margin(1e-7));
        }
        // The wet part: 0.25 x the effect's output at Mix 1.
        Chain full(1.0f);
        Stereo wet = in;
        (void)full.run(wet);
        for (std::size_t i = first; i < in.left.size(); i += 97) {
            REQUIRE(s.left[i] == Catch::Approx(0.75f * in.left[i] + 0.25f * wet.left[i]).margin(1e-6));
        }
    }
    SECTION("100%: the effect's output exactly; 0%: the input exactly")
    {
        Chain full(1.0f);
        Stereo s = in;
        (void)full.run(s);
        auto alone = reverb(params({}));
        Stereo ref = in;
        run(*alone, ref);
        CHECK(s.left == ref.left);
        CHECK(s.right == ref.right);

        Chain dry(0.0f);
        Stereo d = in;
        (void)dry.run(d);
        CHECK(d.left == in.left);
        CHECK(d.right == in.right);
    }
}

TEST_CASE("reverb fx: copy_state_from continues identically (a move)", "[fx][reverb]")
{
    for (const bool gliding : {false, true}) {
        auto a = reverb(params({{R::decay, 3.0f}, {R::pre_delay, 120.0f}}));
        Stereo s = noise(48000, 0.5f, 11);
        run(*a, s);
        if (gliding) { // the lines and Pre mid-glide
            a->set_params(params({{R::decay, 3.0f}, {R::pre_delay, 20.0f}, {R::size, 1.0f}}));
            Stereo more = noise(block * 8, 0.5f, 12);
            run(*a, more);
        }
        auto b = reverb(params({{R::size, 0.1f}}));
        Stereo junk = noise(48000, 0.9f, 13); // something of its own in its lines
        run(*b, junk);
        b->copy_state_from(*a);
        const Stereo next = noise(48000 * 2, 0.5f, 14);
        Stereo sa = next;
        Stereo sb = next;
        run(*a, sa);
        run(*b, sb);
        INFO("gliding " << gliding);
        CHECK(sa.left == sb.left);
        CHECK(sa.right == sb.right);
    }
}

TEST_CASE("reverb fx: running, moving and clearing in every track doesn't allocate or lock on the audio thread",
          "[fx][reverb][engine][realtime][rt-guard]")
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
            REQUIRE(engine.set_track_fx(t, 0, EffectType::reverb));
            REQUIRE(engine.set_track_fx(t, 2, EffectType::reverb));
        }
        std::vector<float> out;
        for (int round = 0; round < 40; ++round) {
            for (std::size_t t = 0; t < engine.track_count(); ++t) {
                const auto k = static_cast<std::size_t>(round * 5 + static_cast<int>(t) * 3);
                const std::size_t slot = k % 2 == 0 ? 0 : 2;
                (void)engine.set_track_fx_param(t, slot, R::size, static_cast<float>(k % 5) * 0.25f);
                (void)engine.set_track_fx_param(t, slot, R::decay, 0.2f + static_cast<float>(k % 7) * 2.0f);
                (void)engine.set_track_fx_param(t, slot, R::pre_delay, static_cast<float>(k % 9) * 25.0f);
                (void)engine.set_track_fx_param(t, slot, R::damp, static_cast<float>(k % 3) * 0.5f);
                (void)engine.set_track_fx_param(t, slot, R::width, static_cast<float>(k % 4) / 3.0f);
                (void)engine.set_track_fx_param(t, slot, R::freeze, static_cast<float>((k / 3) % 2));
                (void)engine.set_track_fx_param(t, slot, R::tail_on_stop, static_cast<float>((k / 2) % 2));
                (void)engine.set_track_fx_mix(t, slot, static_cast<float>(k % 3) * 0.5f);
                if (k % 7 == 0) {
                    (void)engine.move_track_fx(t, k % 3, 1); // a move: the state copy
                }
                if (k % 11 == 0) {
                    (void)engine.set_track_fx_on(t, slot, k % 2 == 0);
                }
            }
            if (round % 4 == 0) {
                REQUIRE(engine.push_command(Command::make_transport(
                    round % 8 == 0 ? TransportAction::start : TransportAction::stop, 0, false)));
            }
            if (round == 20) {
                REQUIRE(engine.panic(true));
            }
            out.clear();
            render(engine, out, 3);
            for (const float v : out) {
                REQUIRE(std::isfinite(v));
            }
        }
        CHECK(log.total() == 0);
        CHECK(engine.dropped_events() == 0);
    } else {
        SUCCEED("guard compiled out in release builds");
    }
}
