// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The ARP's Rate from 1 BAR to 1/32 (issue #437, ADR 0459): six steps, slow
// to fast; 1 BAR is the meter's bar (3 beats in 3/4), its steps on the bar
// lines, following a meter change; FEEL and SWING on every step; a
// modulation target over the six steps, its changes landing on the grid.

#include "support/test_samples.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/midi_fx.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <initializer_list>
#include <string>
#include <utility>
#include <vector>

using namespace pun::engine;

namespace {

constexpr double rate = 48000.0;
constexpr std::int64_t beat = 24000; // 120 BPM at 48 kHz
using A = ArpMidiEffect;

template <typename E>
constexpr std::size_t at(E e) noexcept
{
    return static_cast<std::size_t>(e);
}

// The grid at `now`: beat 0 at frame 0, 120 BPM, `per_bar` beats a bar from
// `anchor` on (before it 4/4 from beat 0; anchor 0: from the start). The
// clock takes a new meter up once its bar line's frame is rendered: just
// after it.
struct Meter {
    std::uint32_t per_bar = 4;
    std::int64_t anchor = 0;
};

MidiFxTime grid(std::int64_t now, Meter m = {})
{
    MidiFxTime t;
    t.now = now;
    t.sample_rate = rate;
    t.beat_frames = static_cast<double>(beat);
    t.grid_beat = static_cast<double>(now) / static_cast<double>(beat);
    t.next_beat = (now + beat - 1) / beat;
    t.frames_to_next_beat = t.next_beat * beat - now;
    t.tempo_bpm = 120.0;
    const bool after = m.anchor == 0 || now > m.anchor * beat;
    t.beats_per_bar = after ? m.per_bar : 4u;
    t.meter_beat = after ? m.anchor : 0;
    return t;
}

struct Sink final : MidiNoteSink {
    std::vector<std::int64_t> ons;
    void midi_fx_out(const MidiNote& n, std::int64_t now) noexcept override
    {
        if (n.on) {
            ons.push_back(now);
        }
    }
};

struct Rig {
    MidiFxChain chain;
    Sink sink;
    std::int64_t now = 0;
    Meter meter;

    explicit Rig(std::initializer_list<std::pair<std::size_t, float>> params, Meter m = {}) : meter(m)
    {
        chain.prepare(rate);
        REQUIRE(chain.set(0, MidiFxType::arp));
        for (const auto& [i, v] : params) {
            REQUIRE(chain.set_param(0, i, v));
        }
        chain.sync(grid(0, meter), sink);
    }
    A& arp() { return static_cast<A&>(*chain.unit(0)->effect); }
    void key(std::uint8_t p) { chain.note(MidiNote{p, 0.8f, true}, grid(now, meter), sink); }
    void run(std::int64_t until)
    {
        for (std::int64_t due = chain.next_due(); due < until; due = chain.next_due()) {
            due = std::max(due, now); // 0: at once (a change of rate)
            now = due;
            chain.advance(grid(now, meter), sink);
        }
        now = until;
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

} // namespace

TEST_CASE("arp rate slider: six steps from 1 BAR to 1/32, their lengths and names", "[midi-fx][arp][arp-rate]")
{
    CHECK(A::division_count == 6);
    CHECK(A::min_division == A::bar_division);
    CHECK(A::half_division == A::bar_division + 1);
    CHECK(A::max_division == 3);
    CHECK(A::defaults().values[A::division] == 2.0f); // 1/16, as before
    // In 4/4 and 3/4: 1 BAR is the meter's bar; the rest don't depend on it.
    const std::array<double, 6> four{4.0, 2.0, 1.0, 0.5, 0.25, 0.125};
    const std::array<double, 6> three{3.0, 2.0, 1.0, 0.5, 0.25, 0.125};
    const std::array<const char*, 6> names{"1 BAR", "1/2", "1/4", "1/8", "1/16", "1/32"};
    for (int d = A::min_division; d <= A::max_division; ++d) {
        const auto i = static_cast<std::size_t>(d - A::min_division);
        CAPTURE(d);
        CHECK(A::step_beats(d, 0, 4) == four[i]);
        CHECK(A::step_beats(d, 0, 3) == three[i]);
        CHECK(A::step_beats(d, 1, 3) == three[i] * 2.0 / 3.0); // triplet
        CHECK(A::step_beats(d, 2, 4) == four[i] * 1.5);        // dotted
        CHECK(std::string(A::division_name(d, 0)) == names[i]);
    }
    CHECK(A::step_beats(A::bar_division, 0) == 4.0); // no meter given: 4/4
    CHECK(A::step_beats(A::bar_division, 0, 0) == 4.0);
    CHECK(std::string(A::division_name(A::bar_division, 1)) == "1 BAR T");
    CHECK(std::string(A::division_name(A::half_division, 2)) == "1/2D");
    CHECK(std::string(A::division_name(-9, 0)) == "1 BAR"); // clamped
    CHECK(std::string(A::division_name(9, 0)) == "1/32");
    // Out of range or NaN in the parameters: clamped, or the default.
    Rig low({{A::division, -7.0f}});
    CHECK(low.arp().grid().step == 4.0);
    Rig high({{A::division, 9.0f}});
    CHECK(high.arp().grid().step == 0.125);
}

TEST_CASE("arp rate slider: 1 BAR and 1/2 land on the grid in 4/4 and 3/4, with FEEL and SWING",
          "[midi-fx][arp][arp-rate]")
{
    struct Case {
        int division;
        int feel;
        float swing;
        std::uint32_t per_bar;
        std::vector<std::int64_t> beats_x6; // each step's grid beat x 6
    };
    const std::vector<Case> cases{
        {A::bar_division, 0, 0.5f, 4, {0, 24, 48, 72}},
        {A::bar_division, 0, 0.5f, 3, {0, 18, 36, 54}},
        {A::half_division, 0, 0.5f, 4, {0, 12, 24, 36}},
        {A::half_division, 0, 0.5f, 3, {0, 12, 24, 36}}, // half notes across 3/4's bar lines
        {A::bar_division, 1, 0.5f, 3, {0, 12, 24, 36}},  // 1 BAR T in 3/4: 2 beats
        {A::half_division, 2, 0.5f, 4, {0, 18, 36, 54}}, // 1/2D: 3 beats
        {A::bar_division, 0, 0.75f, 4, {0, 36, 48, 84}}, // swing: every second step a half step late
        {A::half_division, 0, 0.625f, 3, {0, 15, 24, 39}},
    };
    for (const Case& c : cases) {
        CAPTURE(c.division, c.feel, c.swing, c.per_bar);
        Rig r({{A::division, static_cast<float>(c.division)},
               {A::feel, static_cast<float>(c.feel)},
               {A::swing, c.swing}},
              Meter{c.per_bar, 0});
        r.key(60);
        r.run(c.beats_x6.back() * beat / 6 + 1);
        std::vector<std::int64_t> want;
        for (const std::int64_t b : c.beats_x6) {
            want.push_back(b * beat / 6);
        }
        CHECK(r.sink.ons == want);
        CHECK(r.arp().grid().origin == 0.0);
    }
}

TEST_CASE("arp rate slider: 1 BAR follows a meter change onto the new bar lines", "[midi-fx][arp][arp-rate]")
{
    // 4/4 up to beat 16, then 3/4 from there: bar lines at 16, 19, 22 (not
    // 18, 21 as multiples of 3 would give).
    Rig r({{A::division, static_cast<float>(A::bar_division)}}, Meter{3, 16});
    r.key(60);
    r.run(22 * beat + 1);
    CHECK(r.sink.ons == std::vector<std::int64_t>{0, 4 * beat, 8 * beat, 12 * beat, 16 * beat, 19 * beat, 22 * beat});
    CHECK(r.arp().grid().step == 3.0);
    CHECK(r.arp().grid().origin == 1.0); // 16 mod 3
    CHECK(r.arp().grid().last == 22.0);

    // 1/2 doesn't move with the meter.
    Rig h({{A::division, static_cast<float>(A::half_division)}}, Meter{3, 16});
    h.key(60);
    h.run(20 * beat + 1);
    CHECK(h.sink.ons.back() == 20 * beat);
    CHECK(h.arp().grid().origin == 0.0);
}

TEST_CASE("arp rate slider: Rate is a modulation target over its six steps; a change lands on the grid",
          "[midi-fx][arp][arp-rate][modulation]")
{
    const ModParamSpec* spec = midi_fx_mod_spec(MidiFxType::arp, A::division);
    REQUIRE(spec != nullptr);
    CHECK(spec->min == static_cast<float>(A::min_division));
    CHECK(spec->max == static_cast<float>(A::max_division));
    CHECK(midi_fx_mod_spec(MidiFxType::arp, A::feel) == nullptr); // still a choice

    // A modulator sweeping the chain's sum from the bottom to the top: each
    // fifth of the range one step, slow to fast.
    Rig r({});
    std::array<float, midi_fx_mod_size> sums{};
    const float base = mod_to_unit(*spec, 2.0f); // 1/16
    CHECK(std::abs(base - 0.8f) < 1e-6f);
    const std::array<double, 6> lengths{4.0, 2.0, 1.0, 0.5, 0.25, 0.125};
    for (std::size_t i = 0; i < lengths.size(); ++i) {
        sums[A::division] = static_cast<float>(i) * 0.2f - base + 0.001f;
        r.chain.modulate(sums.data());
        CAPTURE(i);
        CHECK(r.arp().grid().step == lengths[i]);
    }
    r.chain.modulate(nullptr);
    CHECK(r.arp().grid().step == 0.25);

    // Running at 1/16, moved to 1/4 in the middle of a beat: the steps go
    // on at 1/16 up to it, then on the beats.
    Rig m({});
    m.key(60);
    m.run(beat + 100);
    sums[A::division] = mod_to_unit(*spec, 0.0f) - base;
    m.chain.modulate(sums.data());
    m.run(4 * beat + 1);
    CHECK(m.sink.ons == std::vector<std::int64_t>{0, beat / 4, beat / 2, 3 * beat / 4, beat, 2 * beat, 3 * beat,
                                                  4 * beat});
}

TEST_CASE("arp rate slider: a MACRO assigned to Rate sweeps the engine's ARP across the steps",
          "[midi-fx][arp][arp-rate][modulation][engine]")
{
    Engine engine(manual_config());
    engine.set_master_limit_on(false);
    engine.prepare(rate, 256);
    engine.publish(0, pun::test::sampler_snapshot(pun::test::dc_sample(0.5f, 960000), 60,
                                                  pun::test::instant_envelope()));
    REQUIRE(engine.set_track_midi_fx(0, 0, MidiFxType::arp));
    ModulatorSettings macro = default_modulator_settings(ModType::macro);
    macro.values[at(MacroSetting::smoothing_ms)] = 0.0f;
    macro.values[at(MacroSetting::value)] = 0.0f;
    REQUIRE(engine.set_modulator(0, macro) == ModResult::ok);
    ModAssignment a;
    a.modulator = 0;
    a.target = midi_fx_address(0, 0, A::division);
    a.from = -0.8f; // from 1/16 (0.8 of the range) down to 1 BAR ...
    a.to = 0.2f;    // ... and up to 1/32
    REQUIRE(engine.assign_modulation(a) == ModResult::ok);
    REQUIRE(engine.push_command(Command::make_note_on(60, 0.8f)));

    std::vector<std::int64_t> ons;
    std::int64_t now = 0;
    const auto run = [&](std::int64_t frames) {
        std::vector<float> l(256);
        std::vector<float> rr(256);
        for (const std::int64_t end = now + frames; now < end;) {
            const auto n = static_cast<std::uint32_t>(std::min<std::int64_t>(256, end - now));
            float* outputs[] = {l.data(), rr.data()};
            engine.render(outputs, 2, n);
            now += n;
            Event e{};
            while (engine.pop_event(e)) {
                if (e.type == EventType::midi_fx_step && e.payload.midi_fx_step.playing) {
                    ons.push_back(e.sample_time);
                }
            }
        }
    };
    // Each macro position: the gap between the last two steps.
    const std::array<std::int64_t, 6> gaps{4 * beat, 2 * beat, beat, beat / 2, beat / 4, beat / 8};
    for (std::size_t i = 0; i < gaps.size(); ++i) {
        CAPTURE(i);
        macro.values[at(MacroSetting::value)] = 0.2f * static_cast<float>(i) + 0.001f;
        REQUIRE(engine.set_modulator(0, macro) == ModResult::ok);
        ons.clear();
        run(gaps[i] * 3 + 4 * beat);
        REQUIRE(ons.size() >= 3);
        CHECK(ons[ons.size() - 1] - ons[ons.size() - 2] == gaps[i]);
        CHECK(ons.back() % gaps[i] == 0); // on the grid
    }
}
