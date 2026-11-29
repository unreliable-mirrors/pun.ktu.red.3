// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// DELAY as a TRACK FX (issue #217, ADR 0245): the return delay's sound in a
// slot. Synced (the 15 rates as one list) or FREE times, feedback, HP / LP
// on the repeats, PING / ST, a tail that rings on after the input stops,
// Tail on Stop, PANIC HOLD, the slot's Mix as dry / wet (30% when added),
// and lines allocated off the audio thread for the rate in use.

#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/delay_effect.hpp>
#include <pun/engine/effect.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/fx_chain.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

using pun::engine::Command;
using pun::engine::DelayEffect;
using pun::engine::EffectParams;
using pun::engine::EffectTime;
using pun::engine::EffectType;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::Event;
using pun::engine::FxChain;
using pun::engine::FxScratch;
using pun::engine::TransportAction;

namespace {

using D = DelayEffect;

constexpr double rate = 48000.0;
constexpr std::uint32_t block = 128;
constexpr double pi = 3.14159265358979323846;

struct Stereo {
    std::vector<float> left;
    std::vector<float> right;
};

Stereo silence(std::size_t frames)
{
    return {std::vector<float>(frames, 0.0f), std::vector<float>(frames, 0.0f)};
}

Stereo sine(std::size_t frames, double hz, float amplitude)
{
    Stereo s = silence(frames);
    for (std::size_t i = 0; i < frames; ++i) {
        s.left[i] = amplitude * static_cast<float>(std::sin(2.0 * pi * hz * static_cast<double>(i) / rate));
        s.right[i] = s.left[i];
    }
    return s;
}

// A clean delay: filters OFF, the given feedback.
EffectParams clean(float feedback)
{
    EffectParams p = pun::engine::default_effect_params(EffectType::delay);
    p.values[D::hp_hz] = D::min_hz;
    p.values[D::lp_hz] = D::max_hz;
    p.values[D::feedback] = feedback;
    return p;
}

EffectParams free_ms(EffectParams p, float ms)
{
    p.values[D::time_mode] = 1.0f;
    p.values[D::free_ms] = ms;
    return p;
}

std::unique_ptr<D> delay(const EffectParams& p)
{
    auto d = std::make_unique<D>();
    d->prepare(rate, block);
    d->set_params(p);
    return d;
}

// Processes `s` in place, block by block, from frame `from`; the tempo and
// the transport per block come from `bpm_at` / `playing_at` (frame -> value).
template <typename Bpm, typename Playing>
void run(D& d, Stereo& s, Bpm bpm_at, Playing playing_at, std::size_t from = 0)
{
    for (std::size_t at = from; at < s.left.size(); at += block) {
        const auto n = static_cast<std::uint32_t>(std::min<std::size_t>(block, s.left.size() - at));
        d.set_time({0.0, bpm_at(at) / 60.0 / rate, playing_at(at)});
        d.process(s.left.data() + at, s.right.data() + at, n);
    }
}

void run(D& d, Stereo& s, double bpm = 120.0)
{
    run(d, s, [bpm](std::size_t) { return bpm; }, [](std::size_t) { return false; });
}

float max_step(const std::vector<float>& x, std::size_t from, std::size_t to)
{
    float m = 0.0f;
    for (std::size_t i = std::max<std::size_t>(from, 1); i < to; ++i) {
        m = std::max(m, std::abs(x[i] - x[i - 1]));
    }
    return m;
}

double rms(const std::vector<float>& x, std::size_t from, std::size_t to)
{
    double sum = 0.0;
    for (std::size_t i = from; i < to; ++i) {
        sum += static_cast<double>(x[i]) * x[i];
    }
    return std::sqrt(sum / static_cast<double>(to - from));
}

float peak(const std::vector<float>& x, std::size_t from, std::size_t to)
{
    float m = 0.0f;
    for (std::size_t i = from; i < to && i < x.size(); ++i) {
        m = std::max(m, std::abs(x[i]));
    }
    return m;
}

// The bilinear (prewarped) 2-pole Butterworth's gain at `hz`.
double lp_gain(double hz, double cutoff)
{
    const double r = std::tan(pi * hz / rate) / std::tan(pi * cutoff / rate);
    return 1.0 / std::sqrt(1.0 + r * r * r * r);
}
double hp_gain(double hz, double cutoff)
{
    const double r = std::tan(pi * hz / rate) / std::tan(pi * cutoff / rate);
    return r * r / std::sqrt(1.0 + r * r * r * r);
}

// A chain on its own, prepared, its slot 0 a DELAY of `p` at `mix`.
struct Rig {
    FxChain chain{16, 0};
    FxScratch scratch;
    double beat = 0.0;

    Rig(const EffectParams& p, float mix)
    {
        scratch.prepare(block);
        chain.prepare(rate, block, 960);
        REQUIRE(chain.set(0, EffectType::delay));
        for (std::size_t i = 0; i < pun::engine::effect_param_count; ++i) {
            REQUIRE(chain.set_param(0, i, p.values[i]));
        }
        REQUIRE(chain.set_mix(0, mix));
    }
    // One block in place; true if the bus may hold sound after it.
    bool process(float* l, float* r, bool has_input, const float* mod = nullptr)
    {
        const bool alive = chain.process(l, r, block, has_input, scratch, {beat, 2.0 / rate, false}, mod);
        beat += 2.0 / rate * block;
        return alive;
    }
    // `s` through the chain, block by block (has_input: the block has sound).
    void run(Stereo& s)
    {
        for (std::size_t at = 0; at + block <= s.left.size(); at += block) {
            bool has = false;
            for (std::uint32_t i = 0; i < block; ++i) {
                has = has || s.left[at + i] != 0.0f || s.right[at + i] != 0.0f;
            }
            (void)process(s.left.data() + at, s.right.data() + at, has);
        }
    }
    [[nodiscard]] const D& effect() const
    {
        const auto u = chain.unit(0);
        return static_cast<const D&>(*u->instance[u->live]);
    }
};

EngineConfig manual_config()
{
    EngineConfig config = pun::test::manual_pitch_cache({}, 12);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    return config;
}

// An engine whose track 0 plays a 50 ms DC burst of 0.5 (note 60), through a
// clean DELAY in slot 0: FREE 100 ms, Fdbk `feedback`, Mix 1 (the repeats
// alone on MAIN once the burst has passed).
std::unique_ptr<Engine> burst_engine(float feedback, bool tail_on_stop)
{
    auto engine = std::make_unique<Engine>(manual_config());
    engine->set_master_limit_on(false); // bit-exact MAIN: no limiter delay (issue #51)
    engine->prepare(rate, block);
    engine->publish(0, pun::test::sampler_snapshot(pun::test::dc_sample(0.5f, 2400), 60,
                                                   pun::test::instant_envelope()));
    REQUIRE(engine->set_track_fx(0, 0, EffectType::delay));
    const EffectParams p = free_ms(clean(feedback), 100.0f);
    for (std::size_t i = 0; i < pun::engine::effect_param_count; ++i) {
        REQUIRE(engine->set_track_fx_param(0, 0, i, p.values[i]));
    }
    REQUIRE(engine->set_track_fx_param(0, 0, D::tail_on_stop, tail_on_stop ? 1.0f : 0.0f));
    REQUIRE(engine->set_track_fx_mix(0, 0, 1.0f));
    return engine;
}

// `blocks` blocks of MAIN's left side.
std::vector<float> render(Engine& engine, std::size_t blocks)
{
    std::vector<float> out;
    std::vector<float> l(block);
    std::vector<float> r(block);
    for (std::size_t b = 0; b < blocks; ++b) {
        std::fill(l.begin(), l.end(), 0.0f);
        std::fill(r.begin(), r.end(), 0.0f);
        float* outputs[] = {l.data(), r.data()};
        engine.render(outputs, 2, block);
        Event e{};
        while (engine.pop_event(e)) {
        }
        out.insert(out.end(), l.begin(), l.end());
    }
    return out;
}

const D& engine_delay(Engine& engine, std::size_t track, std::size_t slot)
{
    const auto u = engine.track_fx_chain(track)->unit(slot);
    return static_cast<const D&>(*u->instance[u->live]);
}

} // namespace

TEST_CASE("delay fx: type, parameters, rates, Mix and modulation", "[fx][delay-fx]")
{
    CHECK(pun::engine::valid_effect_type(EffectType::delay));
    CHECK(static_cast<int>(EffectType::delay) == 8);
    CHECK(std::string(pun::engine::effect_type_name(EffectType::delay)) == "DELAY");
    CHECK(dynamic_cast<D*>(pun::engine::make_effect(EffectType::delay).get()) != nullptr);

    const EffectParams p = pun::engine::default_effect_params(EffectType::delay);
    CHECK(p.values[D::time_mode] == 0.0f); // synced
    CHECK(p.values[D::rate] == 8.0f);
    CHECK(std::string(D::rate_name(8)) == "1/8D");
    CHECK(p.values[D::free_ms] == 375.0f);
    CHECK(p.values[D::feedback] == 0.35f);
    CHECK(p.values[D::hp_hz] == 80.0f);
    CHECK(p.values[D::lp_hz] == 8000.0f);
    CHECK(p.values[D::ping_pong] == 0.0f);    // ST
    CHECK(p.values[D::tail_on_stop] == 1.0f); // on
    CHECK(D::time_ms(p, 120.0) == Catch::Approx(375.0));

    // The 15 rates: TREMOLO's 5 divisions x 3 feels, division-major.
    const char* names[] = {"1/2",  "1/2T",  "1/2D",  "1/4",  "1/4T",  "1/4D",  "1/8",  "1/8T",
                           "1/8D", "1/16",  "1/16T", "1/16D", "1/32", "1/32T", "1/32D"};
    static_assert(std::size(names) == D::rate_count);
    for (int i = 0; i < D::rate_count; ++i) {
        CAPTURE(i);
        CHECK(std::string(D::rate_name(i)) == names[i]);
        CHECK(D::rate_beats(i) == pun::engine::TremoloEffect::cycle_beats(i / 3, i % 3));
    }
    CHECK(std::string(D::rate_name(15)) == "?");

    // The slot's Mix is dry / wet: a new DELAY's is 30%; other types stay 1.
    CHECK(pun::engine::default_effect_mix(EffectType::delay) == 0.3f);
    CHECK(pun::engine::default_effect_mix(EffectType::tremolo) == 1.0f);
    FxChain chain(16, 0);
    REQUIRE(chain.set(2, EffectType::delay));
    REQUIRE(chain.set(3, EffectType::filter));
    CHECK(chain.status().slots[2].mix == 0.3f);
    CHECK(chain.status().slots[3].mix == 1.0f);
    REQUIRE(chain.duplicate(2));
    CHECK(chain.status().slots[3].type == EffectType::delay);
    CHECK(chain.status().slots[3].mix == 0.3f);

    // Modulation: the continuous ones, in the tiles' units; the rest are choices.
    using pun::engine::effect_mod_spec;
    using pun::engine::ModCurve;
    REQUIRE(effect_mod_spec(EffectType::delay, D::free_ms) != nullptr);
    CHECK(effect_mod_spec(EffectType::delay, D::free_ms)->min == 1.0f);
    CHECK(effect_mod_spec(EffectType::delay, D::free_ms)->max == 2000.0f);
    CHECK(effect_mod_spec(EffectType::delay, D::free_ms)->curve == ModCurve::log);
    REQUIRE(effect_mod_spec(EffectType::delay, D::feedback) != nullptr);
    CHECK(effect_mod_spec(EffectType::delay, D::feedback)->max == 0.95f);
    CHECK(effect_mod_spec(EffectType::delay, D::feedback)->curve == ModCurve::linear);
    for (const std::size_t f : {D::hp_hz, D::lp_hz}) {
        REQUIRE(effect_mod_spec(EffectType::delay, f) != nullptr);
        CHECK(effect_mod_spec(EffectType::delay, f)->min == 20.0f);
        CHECK(effect_mod_spec(EffectType::delay, f)->max == 20000.0f);
        CHECK(effect_mod_spec(EffectType::delay, f)->curve == ModCurve::log);
    }
    for (const std::size_t c : {D::time_mode, D::rate, D::ping_pong, D::tail_on_stop}) {
        CHECK(effect_mod_spec(EffectType::delay, c) == nullptr);
    }
}

TEST_CASE("delay fx: the lines are allocated off the audio thread, for the rate in use", "[fx][delay-fx]")
{
    D d;
    CHECK(d.buffer_bytes() == 0); // not prepared: nothing
    d.prepare(48000.0, block);
    CHECK(D::line_frames(48000.0) == 131072u); // 2000 ms + 8 frames, a power of two
    CHECK(d.buffer_bytes() == 2u * 131072u * sizeof(float)); // 1 MB
    d.prepare(96000.0, block);
    CHECK(d.buffer_bytes() == 2u * 262144u * sizeof(float));
    d.prepare(44100.0, block);
    CHECK(d.buffer_bytes() == 2u * 131072u * sizeof(float)); // a lower rate frees the larger lines

    // In a chain: an empty slot holds nothing; a DELAY made before the
    // chain is prepared is sized at prepare(), one made after at once (both
    // on the control side).
    FxChain chain(16, 0);
    REQUIRE(chain.set(0, EffectType::delay));
    const auto early = chain.unit(0);
    CHECK(static_cast<const D&>(*early->instance[0]).buffer_bytes() == 0);
    chain.prepare(rate, block, 960);
    CHECK(static_cast<const D&>(*early->instance[0]).buffer_bytes() == 2u * 131072u * sizeof(float));
    CHECK(static_cast<const D&>(*early->instance[1]).buffer_bytes() == 2u * 131072u * sizeof(float));
    REQUIRE(chain.set(1, EffectType::delay));
    CHECK(static_cast<const D&>(*chain.unit(1)->instance[0]).buffer_bytes() == 2u * 131072u * sizeof(float));
    CHECK(chain.unit(2) == nullptr);
}

TEST_CASE("delay fx: synced times are locked to the tempo", "[fx][delay-fx]")
{
    SECTION("every rate at 120 bpm comes back exactly at its frame")
    {
        for (int i = 0; i < D::rate_count; ++i) {
            EffectParams p = clean(0.0f);
            p.values[D::rate] = static_cast<float>(i);
            auto d = delay(p);
            const auto frames = static_cast<std::size_t>(std::lround(D::rate_beats(i) * 24000.0));
            Stereo s = silence(frames + 1000);
            s.left[100] = 0.5f;
            s.right[100] = -0.5f;
            run(*d, s);
            CAPTURE(i, frames);
            CHECK(d->delay_frames() == Catch::Approx(static_cast<double>(frames)).margin(1e-6));
            for (std::size_t k = 0; k < s.left.size(); ++k) {
                const float expect = k == 100 + frames ? 0.5f : 0.0f;
                REQUIRE(s.left[k] == Catch::Approx(expect).margin(1e-5));
                REQUIRE(s.right[k] == Catch::Approx(-expect).margin(1e-5));
            }
        }
    }
    SECTION("1/8D at 120 bpm: 18000 frames, the repeats every 18000")
    {
        auto d = delay(clean(0.5f));
        Stereo s = silence(60000);
        s.left[100] = 0.5f;
        s.right[100] = 0.5f;
        run(*d, s);
        for (std::size_t i = 0; i < s.left.size(); ++i) {
            const float expect = i == 18100 ? 0.5f : i == 36100 ? 0.25f : i == 54100 ? 0.125f : 0.0f;
            CAPTURE(i);
            REQUIRE(s.left[i] == expect);
        }
    }
    SECTION("another tempo: 1/16 at 90 bpm is 8000 frames; a slow one clamps to 2000 ms")
    {
        EffectParams p = clean(0.0f);
        p.values[D::rate] = 9.0f; // 1/16
        auto d = delay(p);
        Stereo s = silence(10000);
        s.left[0] = 1.0f;
        run(*d, s, 90.0);
        CHECK(d->delay_frames() == Catch::Approx(8000.0).margin(1e-6));
        CHECK(s.left[8000] == Catch::Approx(1.0f).margin(1e-5));
        CHECK(D::time_ms(p, 90.0) == Catch::Approx(1000.0 / 6.0));

        p.values[D::rate] = 2.0f; // 1/2D: 3 beats, 4.5 s at 40 bpm
        auto slow = delay(p);
        Stereo t = silence(1024);
        run(*slow, t, 40.0);
        CHECK(slow->target_frames() == 96000.0);
        CHECK(D::time_ms(p, 40.0) == 2000.0);
    }
    SECTION("a tempo change glides the head (tape), at most 1 frame per frame, and lands exactly")
    {
        auto d = delay(clean(0.0f));
        const float amp = 0.5f;
        Stereo s = sine(48000 * 4, 440.0, amp);
        const auto bpm = [](std::size_t at) { return at < 48000 ? 120.0 : 140.0; };
        run(*d, s, bpm, [](std::size_t) { return true; });
        const float nominal = static_cast<float>(2.0 * pi * 440.0 / rate) * amp;
        CHECK(max_step(s.left, 48000, s.left.size()) <= 2.0f * nominal * 1.05f);
        CHECK(d->target_frames() == Catch::Approx(0.75 * 60.0 / 140.0 * rate));
        CHECK(d->delay_frames() == d->target_frames());
    }
}

TEST_CASE("delay fx: FREE times are exact, clamped to 1..2000 ms", "[fx][delay-fx]")
{
    for (const float ms : {250.0f, 1.0f, 2000.0f, 3000.0f}) {
        auto d = delay(free_ms(clean(0.0f), ms));
        Stereo s = silence(100000);
        s.left[10] = 1.0f;
        run(*d, s);
        const auto frames = static_cast<std::size_t>(std::min(ms, 2000.0f) * 48.0f);
        CAPTURE(ms);
        CHECK(s.left[10 + frames] == 1.0f);
        float others = 0.0f;
        for (std::size_t i = 0; i < s.left.size(); ++i) {
            others = std::max(others, i == 10 + frames ? 0.0f : std::abs(s.left[i]));
        }
        CHECK(others == 0.0f);
    }
    // FREE ignores the tempo.
    auto d = delay(free_ms(clean(0.0f), 100.0f));
    Stereo s = silence(10000);
    s.left[0] = 1.0f;
    run(*d, s, 77.0);
    CHECK(s.left[4800] == 1.0f);
}

TEST_CASE("delay fx: feedback decays by Fdbk per repeat and can't run away", "[fx][delay-fx]")
{
    SECTION("measured decay")
    {
        auto d = delay(free_ms(clean(0.6f), 100.0f));
        Stereo s = silence(4800 * 8 + 10);
        s.left[0] = 0.9f;
        run(*d, s);
        for (int n = 1; n < 8; ++n) {
            CAPTURE(n);
            CHECK(s.left[4800 * static_cast<std::size_t>(n)] == Catch::Approx(0.9 * std::pow(0.6, n - 1)).epsilon(1e-5));
        }
    }
    SECTION("Fdbk 1 is clamped to 0.95; loud noise for 10 s stays bounded")
    {
        auto d = delay(free_ms(clean(1.0f), 20.0f));
        Stereo s = silence(480000);
        std::uint32_t seed = 1;
        for (std::size_t i = 0; i < s.left.size(); ++i) {
            seed = seed * 1664525u + 1013904223u;
            s.left[i] = static_cast<float>(seed >> 8) / 8388608.0f - 1.0f;
            s.right[i] = -s.left[i];
        }
        run(*d, s);
        float most = 0.0f;
        for (std::size_t i = 0; i < s.left.size(); ++i) {
            REQUIRE(std::isfinite(s.left[i]));
            most = std::max({most, std::abs(s.left[i]), std::abs(s.right[i])});
        }
        CHECK(most < 3.0f);
        CHECK(most > 1.0f);

        auto e = delay(free_ms(clean(1.0f), 100.0f));
        Stereo t = silence(4800 * 3 + 10);
        t.left[0] = 0.5f;
        run(*e, t);
        CHECK(t.left[9600] / t.left[4800] == Catch::Approx(0.95).epsilon(1e-5));
    }
}

TEST_CASE("delay fx: HP and LP on the repeats", "[fx][delay-fx]")
{
    const auto measure = [](float hp, float lp, double hz) {
        EffectParams p = free_ms(clean(0.5f), 500.0f);
        p.values[D::hp_hz] = hp;
        p.values[D::lp_hz] = lp;
        auto d = delay(p);
        Stereo s = sine(24000 * 4, hz, 0.5f);
        std::fill(s.left.begin() + 9600, s.left.end(), 0.0f); // a 200 ms burst
        std::fill(s.right.begin() + 9600, s.right.end(), 0.0f);
        const double in = rms(sine(9600, hz, 0.5f).left, 2400, 7200);
        run(*d, s);
        const double first = rms(s.left, 24000 + 2400, 24000 + 7200);
        const double second = rms(s.left, 48000 + 2400, 48000 + 7200);
        return std::pair<double, double>{first / in, second / first};
    };
    SECTION("LP 1 kHz on a 4 kHz tone: the Butterworth's -24.5 dB per pass")
    {
        const auto [once, next] = measure(D::min_hz, 1000.0f, 4000.0);
        const double h = lp_gain(4000.0, 1000.0);
        CHECK(once == Catch::Approx(h).epsilon(0.01));
        CHECK(next == Catch::Approx(0.5 * h).epsilon(0.01));
    }
    SECTION("HP 1 kHz on a 250 Hz tone")
    {
        const auto [once, next] = measure(1000.0f, D::max_hz, 250.0);
        const double h = hp_gain(250.0, 1000.0);
        CHECK(once == Catch::Approx(h).epsilon(0.01));
        CHECK(next == Catch::Approx(0.5 * h).epsilon(0.01));
    }
    SECTION("-3 dB at the cutoff; the defaults (80 Hz / 8 kHz) pass 1 kHz")
    {
        CHECK(20.0 * std::log10(measure(D::min_hz, 2000.0f, 2000.0).first) == Catch::Approx(-3.01).margin(0.05));
        const auto [pass, next] = measure(D::default_hp_hz, D::default_lp_hz, 1000.0);
        CHECK(20.0 * std::log10(pass) == Catch::Approx(0.0).margin(0.1));
        CHECK(next == Catch::Approx(0.5).epsilon(0.01));
    }
}

TEST_CASE("delay fx: PING alternates the sides; ST keeps them", "[fx][delay-fx]")
{
    for (const bool ping : {true, false}) {
        EffectParams p = clean(0.5f);
        p.values[D::ping_pong] = ping ? 1.0f : 0.0f;
        auto d = delay(p);
        Stereo s = silence(18000 * 5);
        s.left[0] = 0.5f;
        s.right[0] = 0.5f;
        run(*d, s);
        CAPTURE(ping);
        if (ping) {
            CHECK(s.left[18000] == 0.5f);
            CHECK(s.right[18000] == 0.0f);
            CHECK(s.left[36000] == 0.0f);
            CHECK(s.right[36000] == 0.25f);
            CHECK(s.left[54000] == 0.125f);
            CHECK(s.right[54000] == 0.0f);
            CHECK(s.right[72000] == 0.0625f);
        } else {
            for (const std::size_t n : {1u, 2u, 3u, 4u}) {
                const float expect = 0.5f * static_cast<float>(std::pow(0.5, n - 1));
                CHECK(s.left[18000 * n] == expect);
                CHECK(s.right[18000 * n] == expect);
            }
        }
    }
}

TEST_CASE("delay fx: the tail rings on after the input stops, then the chain rests", "[fx][delay-fx]")
{
    Rig rig(clean(0.5f), 1.0f);
    std::vector<float> l(block, 0.0f);
    std::vector<float> r(block, 0.0f);
    for (int b = 0; b < 10; ++b) { // asleep: the new slot settles
        std::fill(l.begin(), l.end(), 0.0f);
        std::fill(r.begin(), r.end(), 0.0f);
        CHECK_FALSE(rig.process(l.data(), r.data(), false));
    }
    std::fill(l.begin(), l.end(), 0.0f);
    std::fill(r.begin(), r.end(), 0.0f);
    l[0] = 1.0f;
    r[0] = 1.0f;
    CHECK(rig.process(l.data(), r.data(), true));
    CHECK(rig.effect().tail_frames() == pun::engine::Effect::endless_tail);
    // 18000 frames on (at block 140, frame 80) the first repeat: no input since.
    std::vector<float> heard;
    int blocks = 1;
    bool alive = true;
    while (alive && blocks < 4000) {
        std::fill(l.begin(), l.end(), 0.0f);
        std::fill(r.begin(), r.end(), 0.0f);
        alive = rig.process(l.data(), r.data(), false);
        heard.insert(heard.end(), l.begin(), l.end());
        ++blocks;
    }
    CHECK(heard[18000 - block] == 1.0f);
    CHECK(heard[36000 - block] == 0.5f);
    CHECK(heard[18000 * 5 - block] == 0.0625f);
    // 0.5^20 is under -120 dBFS: idle after about 21 repeats, then it rests.
    CHECK_FALSE(alive);
    CHECK(blocks * static_cast<int>(block) > 18000 * 20);
    CHECK(blocks * static_cast<int>(block) < 18000 * 23);
    CHECK(rig.effect().idle());
    CHECK(rig.effect().tail_frames() == 0);
}

TEST_CASE("delay fx: Tail on Stop", "[fx][delay-fx]")
{
    const auto stop_run = [](bool tail) {
        EffectParams p = clean(0.8f);
        p.values[D::tail_on_stop] = tail ? 1.0f : 0.0f;
        auto d = delay(p);
        Stereo s = sine(48000 * 3, 440.0, 0.5f);
        std::fill(s.left.begin() + 9600, s.left.end(), 0.0f); // 200 ms of input
        std::fill(s.right.begin() + 9600, s.right.end(), 0.0f);
        s.left[96000] = 0.25f; // played after the stop (at 2 s)
        // The transport stops at frame 40960 (a block boundary), in the second repeat.
        run(*d, s, [](std::size_t) { return 120.0; }, [](std::size_t at) { return at < 40960; });
        return s;
    };
    SECTION("on: the repeats ring on")
    {
        const Stereo s = stop_run(true);
        CHECK(rms(s.left, 54000 + 1000, 54000 + 8000) > 0.1);
    }
    SECTION("off: faded out over 10 ms, forgotten; what is played after the stop echoes")
    {
        const Stereo s = stop_run(false);
        CHECK(rms(s.left, 36000 + 1000, 40000) > 0.2);
        CHECK(max_step(s.left, 40950, 40960 + 960) < 0.07f); // the sine's step + the fade's
        for (std::size_t i = 40960 + 480; i < 96000; ++i) {
            REQUIRE(s.left[i] == 0.0f);
        }
        CHECK(s.left[96000 + 18000] == 0.25f);
        CHECK(s.left[96000 + 36000] == Catch::Approx(0.2f));
    }
    SECTION("off, in the engine: the transport's stop clears the track's repeats")
    {
        for (const bool tail : {false, true}) {
            auto engine = burst_engine(0.8f, tail);
            REQUIRE(engine->push_command(Command::make_transport(TransportAction::start, 0, false)));
            for (int b = 0; b < 2000 && engine->transport_mode() != Engine::transport_playing; ++b) {
                (void)render(*engine, 1);
            }
            REQUIRE(engine->transport_mode() == Engine::transport_playing);
            REQUIRE(engine->push_command(Command::make_note_on(60, 1.0f, 0, 0)));
            const auto before = render(*engine, 100); // the burst and two repeats
            CHECK(peak(before, 0, 4800) == 0.0f); // Mix 1: the repeats alone
            CHECK(peak(before, 4800, 4800 + 2400) > 0.1f);
            REQUIRE(engine->push_command(Command::make_transport(TransportAction::stop)));
            const auto after = render(*engine, 400); // 1 s
            CAPTURE(tail);
            if (tail) {
                CHECK(peak(after, 10000, after.size()) > 0.01f);
            } else {
                for (std::size_t i = 480 + block; i < after.size(); ++i) {
                    REQUIRE(after[i] == 0.0f);
                }
            }
        }
    }
}

TEST_CASE("delay fx: PANIC HOLD clears the tail; PANIC leaves it", "[fx][delay-fx][panic]")
{
    for (const bool hold : {true, false}) {
        auto engine = burst_engine(0.8f, true);
        REQUIRE(engine->push_command(Command::make_note_on(60, 1.0f, 0, 0)));
        const auto before = render(*engine, 100);
        CHECK(peak(before, 4800, 4800 + 2400) > 0.1f);
        REQUIRE(engine->panic(hold));
        const auto after = render(*engine, 400); // 1 s
        CAPTURE(hold);
        if (hold) {
            // Faded out over 10 ms, a silent block, every effect reset, back in:
            // nothing left to echo.
            for (std::size_t i = 1500; i < after.size(); ++i) {
                REQUIRE(after[i] == 0.0f);
            }
            CHECK(engine_delay(*engine, 0, 0).idle());
        } else {
            CHECK(peak(after, 10000, after.size()) > 0.01f); // ADR 0094: PANIC ends notes only
        }
    }
}

TEST_CASE("delay fx: the slot's Mix is the dry / wet", "[fx][delay-fx]")
{
    SECTION("30%: 0.7 of the input, 0.3 of the repeats")
    {
        Rig rig(clean(0.0f), pun::engine::default_effect_mix(EffectType::delay));
        Stereo s = silence(block * 200);
        s.left[block * 10] = 1.0f;
        s.right[block * 10] = 1.0f;
        rig.run(s);
        CHECK(s.left[block * 10] == Catch::Approx(0.7f));
        CHECK(s.left[block * 10 + 18000] == Catch::Approx(0.3f));
        CHECK(peak(s.left, block * 10 + 1, block * 10 + 18000) == 0.0f);
    }
    SECTION("0: the input, bit-exact; 1: the repeats alone")
    {
        for (const float mix : {0.0f, 1.0f}) {
            Rig rig(clean(0.5f), mix);
            Stereo s = sine(block * 400, 300.0, 0.5f);
            const Stereo in = s;
            rig.run(s);
            CAPTURE(mix);
            if (mix == 0.0f) {
                CHECK(s.left == in.left);
                CHECK(s.right == in.right);
            } else {
                CHECK(peak(s.left, 0, 18000) == 0.0f); // nothing of the input before the first repeat
                CHECK(s.left[18000 + 1000] != 0.0f);
            }
        }
    }
    SECTION("OFF stops the tail through the chain's fade; back ON it starts from silence")
    {
        Rig rig(clean(0.5f), 1.0f);
        Stereo s = silence(block * 10);
        s.left[0] = 1.0f;
        rig.run(s);
        REQUIRE(rig.chain.set_on(0, false));
        Stereo off = silence(block * 20); // 20 ms fade, then not run
        rig.run(off);
        REQUIRE(rig.chain.set_on(0, true));
        Stereo on = silence(18000 * 3);
        rig.run(on);
        CHECK(peak(on.left, 0, on.left.size()) == 0.0f);
    }
}

TEST_CASE("delay fx: a move keeps the repeats (copy_state_from)", "[fx][delay-fx]")
{
    SECTION("the copy continues identically")
    {
        auto a = delay(clean(0.5f));
        auto b = delay(clean(0.5f));
        Stereo s = sine(block * 40, 500.0, 0.5f);
        run(*a, s);
        b->copy_state_from(*a);
        Stereo sa = silence(18000 * 3);
        Stereo sb = silence(18000 * 3);
        run(*a, sa);
        run(*b, sb);
        CHECK(sa.left == sb.left);
        CHECK(sa.right == sb.right);
        CHECK(peak(sa.left, 0, sa.left.size()) > 0.1f);
    }
    SECTION("in a chain, swapped with the next slot while it rings (the order crossfades)")
    {
        Rig rig(clean(0.5f), 1.0f);
        REQUIRE(rig.chain.set(1, EffectType::pass_through)); // bit-exact at its defaults
        Stereo s = silence(block * 10);
        s.left[block * 5] = 1.0f;
        rig.run(s);
        REQUIRE(rig.chain.move(0, 1));
        Stereo rest = silence(18000 * 2 + block * 4);
        rig.run(rest);
        CHECK_FALSE(rig.chain.crossfading());
        const std::size_t first = 18000 + block * 5 - block * 10;
        CHECK(rest.left[first] == Catch::Approx(1.0f).margin(1e-6));
        CHECK(rest.left[first + 18000] == Catch::Approx(0.5f).margin(1e-6));
        CHECK(rig.chain.status().slots[1].type == EffectType::delay);
    }
}

TEST_CASE("delay fx: Fdbk is modulatable in a chain", "[fx][delay-fx][modulation]")
{
    const auto second_repeat = [](bool modulated) {
        Rig rig(clean(0.0f), 1.0f);
        std::vector<float> mod(pun::engine::fx_mod_size, 0.0f);
        mod[D::feedback] = 1.0f; // Fdbk to its 0.95 top
        std::vector<float> l(block);
        std::vector<float> r(block);
        std::vector<float> heard;
        for (int b = 0; b < 300; ++b) {
            std::fill(l.begin(), l.end(), 0.0f);
            std::fill(r.begin(), r.end(), 0.0f);
            if (b == 10) {
                l[0] = 1.0f;
            }
            (void)rig.process(l.data(), r.data(), b == 10, modulated ? mod.data() : nullptr);
            heard.insert(heard.end(), l.begin(), l.end());
        }
        return heard[block * 10 + 36000];
    };
    CHECK(second_repeat(false) == 0.0f);
    CHECK(second_repeat(true) == Catch::Approx(0.95f).epsilon(1e-4));
}

TEST_CASE("delay fx: delays in slots, moving every parameter, the transport and PANIC don't allocate or lock",
          "[fx][delay-fx][engine][realtime][rt-guard]")
{
    if constexpr (pun::engine::audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        EngineConfig config = manual_config();
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        engine.prepare(rate, block);
        for (std::size_t t = 0; t < engine.track_count(); ++t) {
            engine.publish(t, pun::test::sampler_snapshot(pun::test::dc_sample(0.02f, 9600), 60,
                                                          pun::test::instant_envelope()));
            // One DELAY per track (slot t % 8), and track 0 full of them.
            REQUIRE(engine.set_track_fx(t, t % pun::engine::fx_slot_count, EffectType::delay));
        }
        for (std::size_t s = 1; s < pun::engine::fx_slot_count; ++s) {
            REQUIRE(engine.set_track_fx(0, s, EffectType::delay));
        }
        std::vector<float> l(block);
        std::vector<float> r(block);
        const auto block_out = [&] {
            float* outputs[] = {l.data(), r.data()};
            engine.render(outputs, 2, block);
            Event e{};
            while (engine.pop_event(e)) {
            }
            for (const float v : l) {
                REQUIRE(std::isfinite(v));
            }
        };
        for (int round = 0; round < 60; ++round) {
            for (std::size_t t = 0; t < engine.track_count(); ++t) {
                const auto k = static_cast<std::size_t>(round * 5 + static_cast<int>(t) * 3);
                if (round % 4 == 0) {
                    REQUIRE(engine.push_command(Command::make_note_on(60, 1.0f, 0, static_cast<std::uint8_t>(t))));
                }
                const std::size_t slot = t == 0 ? k % pun::engine::fx_slot_count : t % pun::engine::fx_slot_count;
                const std::size_t p = k % pun::engine::effect_param_count;
                const float v = p == D::free_ms ? static_cast<float>(k % 400) + 1.0f
                                : p == D::hp_hz || p == D::lp_hz ? static_cast<float>(k % 50) * 400.0f
                                                                  : static_cast<float>(k % 15);
                (void)engine.set_track_fx_param(t, slot, p, v);
                (void)engine.set_track_fx_mix(t, slot, static_cast<float>(k % 3) * 0.5f);
                if (k % 11 == 0) {
                    (void)engine.set_track_fx_on(t, slot, k % 2 == 0);
                }
                if (k % 7 == 0) {
                    (void)engine.move_track_fx(t, slot, slot + 1 < pun::engine::fx_slot_count ? 1 : -1);
                }
            }
            if (round % 10 == 3) {
                REQUIRE(engine.push_command(Command::make_transport(TransportAction::start, 0, false)));
            }
            if (round % 10 == 8) {
                REQUIRE(engine.push_command(Command::make_transport(TransportAction::stop)));
            }
            if (round % 15 == 7) {
                REQUIRE(engine.panic(true));
            }
            for (int b = 0; b < 4; ++b) {
                block_out();
            }
        }
        CHECK(log.total() == 0);
    } else {
        SUCCEED("guard compiled out in release builds");
    }
}
