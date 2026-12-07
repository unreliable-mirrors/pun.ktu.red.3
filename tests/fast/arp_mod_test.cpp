// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The ARP's rate MOD (issue #303, ADR 0348): a note starts each time its
// source modulator rises to 50% or more and sounds until it drops below.
// The effect's rules through a chain, then the engine: when the rises and
// drops are heard, every source type, and no note left hanging.
// And its Velocity (issue #304), in SYNC too: at the end.

#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/midi_fx.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <utility>
#include <vector>

using namespace pun::engine;

namespace {

constexpr double rate = 48000.0;
constexpr std::int64_t sixteenth = 6000; // 120 BPM at 48 kHz
using A = ArpMidiEffect;
using Pitches = std::vector<std::uint8_t>;

template <typename E>
constexpr std::size_t at(E e) noexcept
{
    return static_cast<std::size_t>(e);
}

// ---- the effect, in a chain ----

struct Sink final : MidiNoteSink {
    std::array<int, 128> down{};
    Pitches ons;
    std::vector<float> velocities; // of the note ons
    std::vector<MidiFxStep> steps;
    void midi_fx_out(const MidiNote& n, std::int64_t /*now*/) noexcept override
    {
        down[n.pitch] += n.on ? 1 : -1;
        if (n.on) {
            ons.push_back(n.pitch);
            velocities.push_back(n.velocity);
        }
    }
    void midi_fx_step(std::size_t /*slot*/, const MidiFxStep& s, std::int64_t /*now*/) noexcept override
    {
        steps.push_back(s);
    }
    // The pitches sounding.
    [[nodiscard]] Pitches sounding() const
    {
        Pitches v;
        for (std::size_t p = 0; p < down.size(); ++p) {
            REQUIRE(down[p] >= 0);
            for (int i = 0; i < down[p]; ++i) {
                v.push_back(static_cast<std::uint8_t>(p));
            }
        }
        return v;
    }
};

struct Rig {
    MidiFxChain chain;
    Sink sink;
    std::int64_t now = 0;

    explicit Rig(std::initializer_list<std::pair<std::size_t, float>> params = {})
    {
        chain.prepare(rate);
        REQUIRE(chain.set(0, MidiFxType::arp));
        REQUIRE(chain.set_param(0, A::rate_mode, static_cast<float>(A::rate_mod)));
        for (const auto& [i, v] : params) {
            REQUIRE(chain.set_param(0, i, v));
        }
        sync();
    }
    [[nodiscard]] MidiFxTime time(std::uint32_t high = 0) const
    {
        MidiFxTime t;
        t.now = now;
        t.grid_beat = static_cast<double>(now) / 24000.0;
        t.next_beat = (now + 23999) / 24000;
        t.frames_to_next_beat = t.next_beat * 24000 - now;
        t.mod_high = high;
        return t;
    }
    void sync() { chain.sync(time(), sink); }
    void set(std::size_t i, float v)
    {
        REQUIRE(chain.set_param(0, i, v));
        sync();
    }
    void key(std::uint8_t p, bool on) { chain.note(MidiNote{p, on ? 0.8f : 0.0f, on}, time(), sink); }
    // The next sub-block, with these modulators high.
    void sub(std::uint32_t high)
    {
        now += 32;
        chain.advance(time(high), sink);
    }
};

// ---- the engine ----

EngineConfig manual_config()
{
    EngineConfig config = pun::test::manual_pitch_cache({}, 12);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    return config;
}

ModulatorSettings macro(float value)
{
    ModulatorSettings s = default_modulator_settings(ModType::macro);
    s.values[at(MacroSetting::value)] = value;
    s.values[at(MacroSetting::smoothing_ms)] = 0.0f;
    return s;
}

// 1/16 steps.
ModulatorSettings steps(std::initializer_list<float> values, StepCount count)
{
    ModulatorSettings s = default_modulator_settings(ModType::step);
    s.values[at(StepSetting::count)] = static_cast<float>(count);
    s.values[at(StepSetting::length)] = 0.0f;
    s.values[at(StepSetting::glide_ms)] = 0.0f;
    std::size_t i = 0;
    for (const float v : values) {
        s.values[step_value_setting(i++)] = v;
    }
    return s;
}

ModulatorSettings free_lfo(LfoShape shape, float hz)
{
    ModulatorSettings s = default_modulator_settings(ModType::lfo);
    s.values[at(LfoSetting::shape)] = static_cast<float>(shape);
    s.values[at(LfoSetting::rate_mode)] = static_cast<float>(LfoRateMode::free);
    s.values[at(LfoSetting::free_hz)] = hz;
    return s;
}

// 1 while a note is held on `track`, else 0; inverted by its gate if asked.
ModulatorSettings held_env(std::size_t track, bool inverted = false)
{
    ModulatorSettings s = default_modulator_settings(ModType::env);
    s.values[at(EnvSetting::mode)] = static_cast<float>(EnvMode::adsr);
    s.values[at(EnvSetting::attack_ms)] = 0.0f;
    s.values[at(EnvSetting::decay_ms)] = 0.0f;
    s.values[at(EnvSetting::sustain)] = 1.0f;
    s.values[at(EnvSetting::release_ms)] = 0.0f;
    s.values[at(EnvSetting::trigger)] = static_cast<float>(EnvTrigger::note);
    s.values[at(EnvSetting::velocity)] = 0.0f;
    s.values[at(EnvSetting::note_track)] = static_cast<float>(track);
    if (inverted) {
        s.values[at(GateSetting::on)] = 1.0f;
        s.values[at(GateSetting::low_to)] = 1.0f;
        s.values[at(GateSetting::high_to)] = 0.0f;
    }
    return s;
}

struct Span {
    std::int64_t on = 0;
    std::int64_t off = 0;
};

// Track 0: a DC sample at key 60 with an instant envelope, so the output
// shows each note's first and last frame, through an ARP in MOD on M1.
struct Player {
    Engine engine;
    std::uint32_t size;
    std::int64_t now = 0;
    std::vector<float> out;
    std::vector<std::int64_t> on_frames; // the ARP's notes (its step events)
    Pitches pitches;
    std::vector<int> velocities; // 1-127

    Player(const ModulatorSettings& source, std::uint32_t block, double tempo_bpm = 120.0)
        : engine(manual_config()), size(block)
    {
        engine.set_master_limit_on(false);
        engine.prepare(rate, block);
        REQUIRE(engine.push_command(Command::make_set_tempo(tempo_bpm)));
        engine.publish(0, pun::test::sampler_snapshot(pun::test::dc_sample(0.5f, 480000), 60,
                                                      pun::test::instant_envelope()));
        REQUIRE(engine.set_track_midi_fx(0, 0, MidiFxType::arp));
        param(A::rate_mode, static_cast<float>(A::rate_mod));
        if (source.type != ModType::none) {
            mod(0, source);
        }
    }
    void param(std::size_t i, float v) { REQUIRE(engine.set_track_midi_fx_param(0, 0, i, v)); }
    void mod(std::size_t m, const ModulatorSettings& s) { REQUIRE(engine.set_modulator(m, s) == ModResult::ok); }
    // M(m+1) on the ARP's Velocity.
    void accent(std::size_t m, float from, float to, bool follow_selected = false)
    {
        ModAssignment a;
        a.modulator = static_cast<std::uint8_t>(m);
        a.target = midi_fx_address(0, 0, A::velocity);
        a.from = from;
        a.to = to;
        a.follow_selected = follow_selected;
        REQUIRE(engine.assign_modulation(a) == ModResult::ok);
    }
    void key(std::uint8_t pitch, bool on, std::uint32_t offset = 0)
    {
        REQUIRE(engine.push_command(on ? Command::make_note_on(pitch, 0.8f, offset, 0)
                                       : Command::make_note_off(pitch, offset, 0)));
    }
    void run(std::int64_t frames)
    {
        std::vector<float> l(size);
        std::vector<float> r(size);
        for (const std::int64_t end = now + frames; now < end;) {
            const auto n = static_cast<std::uint32_t>(std::min<std::int64_t>(size, end - now));
            float* outputs[] = {l.data(), r.data()};
            engine.render(outputs, 2, n);
            out.insert(out.end(), l.begin(), l.begin() + n);
            now += n;
            Event e{};
            while (engine.pop_event(e)) {
                if (e.type == EventType::midi_fx_step && e.payload.midi_fx_step.playing) {
                    on_frames.push_back(e.sample_time);
                    pitches.push_back(e.payload.midi_fx_step.pitch);
                    velocities.push_back(e.payload.midi_fx_step.velocity);
                }
            }
        }
    }
    // The notes held at the instrument.
    [[nodiscard]] std::uint32_t held()
    {
        const MidiFxChain* chain = engine.track_midi_fx_chain(0);
        return chain->held_total(chain->running());
    }
    [[nodiscard]] bool silent() { return held() == 0 && out.back() == 0.0f; }
    // The stretches that sound (the last one up to the end if it goes on).
    [[nodiscard]] std::vector<Span> spans() const
    {
        std::vector<Span> v;
        bool on = false;
        for (std::size_t i = 0; i < out.size(); ++i) {
            const bool sounds = std::abs(out[i]) > 1e-4f;
            if (sounds && !on) {
                v.push_back({static_cast<std::int64_t>(i), static_cast<std::int64_t>(out.size())});
            } else if (!sounds && on) {
                v.back().off = static_cast<std::int64_t>(i);
            }
            on = sounds;
        }
        return v;
    }
};

// `frame` is `exact`, or less than a sub-block later.
void check_heard(std::int64_t frame, std::int64_t exact)
{
    CHECK(frame >= exact);
    CHECK(frame < exact + static_cast<std::int64_t>(mod_sub_block));
}

} // namespace

TEST_CASE("arp MOD: the parameters", "[midi-fx][arp][arp-mod]")
{
    // Choices, not targets; 8 stays free among the modulatable ones.
    CHECK(A::rate_mode >= midi_fx_mod_params);
    CHECK(A::source >= midi_fx_mod_params);
    CHECK(A::source < midi_fx_param_count);
    CHECK(A::source_count == static_cast<int>(modulator_count));
    CHECK(A::defaults().values[A::rate_mode] == static_cast<float>(A::rate_sync));
    CHECK(A::defaults().values[A::source] == 0.0f);
    Rig r;
    CHECK(r.chain.follows_mod());
    CHECK_FALSE(r.chain.mod_wake()); // no notes yet
    r.set(A::rate_mode, 0.0f);
    CHECK_FALSE(r.chain.follows_mod());
}

TEST_CASE("arp MOD: each rise plays the next note, each drop ends it", "[midi-fx][arp][arp-mod]")
{
    Rig r({{A::octaves, 2.0f}, {A::source, 3.0f}});
    constexpr std::uint32_t m4 = 1u << 3;
    r.key(60, true);
    r.key(64, true);
    CHECK(r.chain.mod_wake());
    r.sub(~m4); // every other modulator
    CHECK(r.sink.ons.empty());
    for (int i = 0; i < 5; ++i) { // one sub-block high, one low
        r.sub(m4);
        CHECK(r.sink.sounding().size() == 1);
        r.sub(0);
        CHECK(r.sink.sounding().empty());
    }
    CHECK(r.sink.ons == Pitches{60, 64, 72, 76, 60});
    for (int i = 0; i < 500; ++i) { // a long stretch is one note, whatever the grid does
        r.sub(m4);
    }
    CHECK(r.sink.ons.size() == 6);
    CHECK(r.sink.sounding() == Pitches{64});
}

TEST_CASE("arp MOD: keys pressed and released", "[midi-fx][arp][arp-mod]")
{
    SECTION("pressed while high with nothing playing: at once, on the key's frame")
    {
        Rig r;
        r.sub(1);
        r.key(64, true);
        r.key(60, true);
        CHECK(r.sink.ons.empty()); // the frame's notes join first
        r.chain.advance(r.time(1), r.sink);
        CHECK(r.sink.ons == Pitches{60});
        r.key(57, true); // one is playing: it waits for the next rise
        r.sub(1);
        CHECK(r.sink.ons == Pitches{60});
    }
    SECTION("one of several up: the note plays on until the drop; the last one ends it")
    {
        Rig r;
        r.key(60, true);
        r.key(64, true);
        r.sub(1);
        r.key(60, false);
        r.sub(1);
        CHECK(r.sink.sounding() == Pitches{60});
        r.sub(0);
        CHECK(r.sink.sounding().empty());
        r.sub(1);
        CHECK(r.sink.sounding() == Pitches{64});
        r.key(64, false);
        CHECK(r.sink.sounding().empty());
        CHECK_FALSE(r.sink.steps.back().playing);
        CHECK_FALSE(r.chain.mod_wake());
        r.sub(1);
        CHECK(r.sink.sounding().empty());
        r.key(67, true); // in the same high stretch
        r.sub(1);
        CHECK(r.sink.sounding() == Pitches{67});
    }
    SECTION("LATCH plays on; the next keys replace; LATCH off with no key down ends the note")
    {
        Rig r({{A::latch, 1.0f}});
        r.key(60, true);
        r.sub(1);
        r.key(60, false);
        r.sub(1);
        CHECK(r.sink.sounding() == Pitches{60});
        r.sub(0);
        r.sub(1);
        CHECK(r.sink.ons == Pitches{60, 60});
        r.key(64, true);
        r.key(67, true);
        r.sub(0);
        r.sub(1);
        CHECK(r.sink.sounding() == Pitches{64});
        r.key(64, false);
        r.set(A::latch, 0.0f); // 67 is down: the note plays on, then only 67
        r.sub(1);
        CHECK(r.sink.sounding() == Pitches{64});
        r.sub(0);
        r.sub(1);
        CHECK(r.sink.sounding() == Pitches{67});
        r.set(A::latch, 1.0f);
        r.key(67, false);
        r.sub(1);
        CHECK(r.sink.sounding() == Pitches{67});
        r.set(A::latch, 0.0f);
        r.sub(1);
        CHECK(r.sink.sounding().empty());
        CHECK(r.sink.down == std::array<int, 128>{});
    }
}

TEST_CASE("arp MOD: no change leaves a note hanging", "[midi-fx][arp][arp-mod]")
{
    Rig r({{A::latch, 1.0f}});
    r.key(60, true);
    r.key(64, true);
    r.sub(1);
    REQUIRE(r.sink.sounding() == Pitches{60});

    SECTION("the source: the note ends; a new one that is high plays the next")
    {
        r.set(A::source, 1.0f);
        r.sub(1);
        CHECK(r.sink.sounding().empty());
        r.sub(2);
        CHECK(r.sink.sounding() == Pitches{64});
        r.set(A::source, 2.0f);
        r.sub(6);
        CHECK(r.sink.sounding() == Pitches{60});
    }
    SECTION("to SYNC, with a note coming in before the advance; and back")
    {
        r.set(A::rate_mode, 0.0f);
        r.key(67, true);
        CHECK(r.sink.sounding().empty());
        r.set(A::gate, 1.0f);
        r.now = r.chain.next_due();
        r.chain.advance(r.time(), r.sink); // its grid step
        CHECK(r.sink.sounding().size() == 1);
        r.set(A::rate_mode, 1.0f);
        r.sub(0);
        CHECK(r.sink.sounding().empty());
        CHECK(r.chain.next_due() == midi_fx_never); // nothing left on the grid
    }
    SECTION("another type, OFF, removed, BYPASS")
    {
        r.key(60, false);
        r.key(64, false);
        SECTION("type") { REQUIRE(r.chain.set(0, MidiFxType::offset)); }
        SECTION("off") { REQUIRE(r.chain.set_on(0, false)); }
        SECTION("removed") { REQUIRE(r.chain.remove(0)); }
        SECTION("bypass: the latch is kept, and resumes")
        {
            r.chain.set_bypass(true);
            r.sync();
            CHECK(r.sink.sounding().empty());
            CHECK_FALSE(r.chain.follows_mod());
            r.chain.set_bypass(false);
            r.sync();
            r.sub(1);
            CHECK(r.sink.sounding() == Pitches{60});
            r.chain.set_bypass(true);
        }
        r.sync();
        r.sub(1);
        CHECK(r.sink.sounding().empty());
    }
    SECTION("PANIC forgets everything")
    {
        r.chain.panic(&r.sink, r.now);
        r.sink.down.fill(0); // the engine releases the voices
        r.sub(1);
        r.sub(0);
        CHECK(r.sink.down == std::array<int, 128>{});
        CHECK_FALSE(r.chain.mod_wake());
    }
}

TEST_CASE("arp MOD: in a row with other MIDI FX", "[midi-fx][arp][arp-mod]")
{
    // CHORD before it: its notes join on the key's frame; OFFSET after it.
    Rig r;
    REQUIRE(r.chain.set(1, MidiFxType::offset));
    REQUIRE(r.chain.set_param(1, OffsetMidiEffect::offset, 12.0f));
    REQUIRE(r.chain.set(2, MidiFxType::chord));
    REQUIRE(r.chain.move(2, -1));
    REQUIRE(r.chain.move(1, -1)); // CHORD, ARP, OFFSET
    r.sync();
    r.key(60, true);
    for (int i = 0; i < 4; ++i) {
        r.sub(1);
        r.sub(0);
    }
    CHECK(r.sink.ons == Pitches{72, 76, 79, 72});
    r.sub(1);
    r.key(60, false);
    CHECK(r.sink.sounding().empty());
}

TEST_CASE("arp MOD: a STEP's rhythm, neighbouring high steps one long note", "[midi-fx][arp][arp-mod][engine]")
{
    for (const std::uint32_t size : {7u, 64u, 441u, 512u}) {
        CAPTURE(size);
        Player p(steps({0.0f, 1.0f, 0.5f, 0.49f}, StepCount::four), size); // 0.5 is high
        p.key(60, true);
        p.run(12 * sixteenth + 1000);
        const std::vector<Span> s = p.spans();
        REQUIRE(s.size() == 3);
        for (std::size_t i = 0; i < s.size(); ++i) {
            const std::int64_t bar = static_cast<std::int64_t>(i) * 4 * sixteenth;
            check_heard(s[i].on, bar + sixteenth);
            check_heard(s[i].off, bar + 3 * sixteenth);
        }
        CHECK(p.on_frames.size() == 3);
        CHECK(p.engine.dropped_events() == 0);
    }
}

TEST_CASE("arp MOD: an LFO, faster than any division", "[midi-fx][arp][arp-mod][engine]")
{
    for (const std::uint32_t size : {64u, 512u}) {
        CAPTURE(size);
        Player p(free_lfo(LfoShape::square, 40.0f), size); // 1200 frames: high for 600
        p.param(A::division, 0.0f);
        p.key(60, true);
        p.run(48000);
        const std::vector<Span> s = p.spans();
        REQUIRE(s.size() == 40);
        for (std::size_t i = 0; i < s.size(); ++i) {
            // (a cycle's start found by adding up 40 Hz in sub-blocks: one
            // that lands on a sub-block's frame may round to the next)
            const std::int64_t cycle = static_cast<std::int64_t>(i) * 1200;
            CHECK(s[i].on >= cycle);
            CHECK(s[i].on <= cycle + 32);
            CHECK(s[i].off >= cycle + 600);
            CHECK(s[i].off <= cycle + 632);
        }
    }
}

TEST_CASE("arp MOD: RANDOM, MACRO and a GATE", "[midi-fx][arp][arp-mod][engine]")
{
    SECTION("RANDOM on the grid: one note per run of values from 0.5 up")
    {
        ModulatorSettings s = default_modulator_settings(ModType::random);
        s.values[at(RandomSetting::trigger)] = static_cast<float>(RandomTrigger::grid);
        s.values[at(RandomSetting::division)] = 0.0f; // 1/16
        s.values[at(RandomSetting::smoothing_ms)] = 0.0f;
        s.values[at(RandomSetting::seed)] = 7.0f;
        std::vector<std::int64_t> rises;
        bool was = false;
        for (std::int64_t k = 0; k < 32; ++k) {
            const bool high = random_value(7, 0, k) >= 0.5f;
            if (high && !was) {
                rises.push_back(k * sixteenth);
            }
            was = high;
        }
        Player p(s, 256);
        p.key(60, true);
        p.run(32 * sixteenth);
        REQUIRE(rises.size() > 3);
        REQUIRE(p.on_frames.size() == rises.size());
        for (std::size_t i = 0; i < rises.size(); ++i) {
            check_heard(p.on_frames[i], rises[i]);
        }
    }
    SECTION("MACRO, by hand; a late key starts on its own frame")
    {
        Player p(macro(0.49f), 512);
        p.run(512);
        p.key(60, true);
        p.run(1024);
        CHECK(p.spans().empty());
        p.mod(0, macro(0.5f));
        p.run(512);
        REQUIRE(p.spans().size() == 1);
        CHECK(p.spans()[0].on == 1536);
        p.key(60, false, 100);
        p.key(60, true, 333); // the same high stretch
        p.run(512);
        REQUIRE(p.spans().size() == 2);
        CHECK(p.spans()[0].off == 2048 + 100);
        CHECK(p.spans()[1].on == 2048 + 333);
        p.mod(0, macro(0.0f));
        p.run(512);
        CHECK(p.silent());
    }
    SECTION("the GATE's output is what counts")
    {
        ModulatorSettings s = macro(0.2f);
        s.values[at(GateSetting::on)] = 1.0f;
        s.values[at(GateSetting::low_to)] = 1.0f; // low gives 1, high gives 0
        s.values[at(GateSetting::high_to)] = 0.0f;
        Player p(s, 128);
        p.key(60, true);
        p.run(256);
        CHECK(p.held() == 1);
        s.values[at(MacroSetting::value)] = 0.9f;
        p.mod(0, s);
        p.run(256);
        CHECK(p.silent());
    }
}

TEST_CASE("arp MOD: an empty or OFF source rests", "[midi-fx][arp][arp-mod][engine]")
{
    Player p(ModulatorSettings{}, 128);
    p.key(60, true);
    p.run(30000);
    CHECK(p.spans().empty());
    ModulatorSettings off = macro(1.0f);
    off.on = false;
    p.mod(0, off);
    p.run(1280);
    CHECK(p.spans().empty());
    p.mod(0, macro(1.0f));
    p.run(1280);
    CHECK(p.held() == 1);
    p.mod(0, off); // OFF ends the note
    p.run(1280);
    CHECK(p.silent());
    p.mod(0, macro(1.0f));
    p.run(1280);
    CHECK(p.held() == 1);
    REQUIRE(p.engine.clear_modulator(0) == ModResult::ok); // so does clearing it
    p.run(1280);
    CHECK(p.silent());
}

TEST_CASE("arp MOD: a source the ARP's own notes drive can't loop within a sub-block",
          "[midi-fx][arp][arp-mod][engine]")
{
    // High while no note is held on the track: each note makes it drop, in
    // the next sub-block, and its end makes it rise again in the one after.
    for (const std::uint32_t size : {64u, 512u}) {
        CAPTURE(size);
        Player p(held_env(0, true), size);
        p.key(60, true);
        p.run(6400);
        REQUIRE(p.on_frames.size() == 100);
        for (std::size_t i = 0; i < p.on_frames.size(); ++i) {
            CHECK(p.on_frames[i] == static_cast<std::int64_t>(i) * 64);
        }
        p.key(60, false);
        p.run(size);
        CHECK(p.silent());
    }
}

TEST_CASE("arp MOD: the note takes the modulation of its own rise", "[midi-fx][arp][arp-mod][engine]")
{
    // M2 moves an OFFSET after the ARP on the same grid line the note starts on.
    Player p(steps({0.0f, 1.0f, 0.0f, 1.0f}, StepCount::four), 512);
    p.mod(1, steps({0.0f, 1.0f, 1.0f, 0.0f}, StepCount::four));
    REQUIRE(p.engine.set_track_midi_fx(0, 1, MidiFxType::offset));
    ModAssignment a;
    a.modulator = 1;
    a.target = midi_fx_address(0, 1, OffsetMidiEffect::offset);
    a.from = 0.0f;
    a.to = 0.25f; // of -24 .. 24: 12 semitones
    REQUIRE(p.engine.assign_modulation(a) == ModResult::ok);
    p.key(60, true);
    const MidiFxChain& chain = *p.engine.track_midi_fx_chain(0);
    p.run(sixteenth + 512);
    CHECK(chain.held(2, 72) == 1);
    p.run(2 * sixteenth);
    CHECK(chain.held(2, 60) == 1);
    CHECK(chain.held_total(2) == 1);
}

TEST_CASE("arp MOD: a clip's notes, STOP, STOP ALL and PANIC leave nothing hanging",
          "[midi-fx][arp][arp-mod][engine]")
{
    Player p(macro(1.0f), 256);
    ClipContents c;
    c.beats = 4;
    ClipNote n;
    n.pitch = 60;
    n.velocity = 100;
    n.start = 0;
    n.length = 3840;
    c.notes = {n};
    const ClipId id = p.engine.clip_store().create(c);
    REQUIRE(p.engine.push_command(Command::make_transport(TransportAction::start)));
    REQUIRE(p.engine.push_command(Command::make_play_clip(0, id)));
    p.run(120000);
    REQUIRE(p.held() == 1);
    SECTION("STOP")
    {
        REQUIRE(p.engine.push_command(Command::make_transport(TransportAction::stop)));
        p.run(1024);
    }
    SECTION("STOP ALL")
    {
        REQUIRE(p.engine.stop_all(LaunchQuantize::immediate));
        p.run(1024);
    }
    SECTION("PANIC")
    {
        REQUIRE(p.engine.panic());
        p.run(2048);
    }
    CHECK(p.silent());
    CHECK_FALSE(p.engine.track_midi_fx_chain(0)->mod_wake());
}

TEST_CASE("arp MOD: kept by a set, which ends the note sounding when it opens", "[midi-fx][arp][arp-mod][engine][sets]")
{
    Player p(macro(1.0f), 256);
    const SetState blank = Engine(manual_config()).capture_set();
    p.param(A::source, 4.0f);
    p.mod(4, macro(1.0f));
    p.param(A::latch, 1.0f);
    p.key(60, true);
    p.run(512);
    p.key(60, false);
    p.run(512);
    REQUIRE(p.held() == 1);
    const SetState state = p.engine.capture_set();
    CHECK(state.channels[0].midi_fx.slots[0].params[A::rate_mode] == 1.0f);
    CHECK(state.channels[0].midi_fx.slots[0].params[A::source] == 4.0f);
    REQUIRE(p.engine.restore_set(blank));
    p.run(512);
    CHECK(p.held() == 0);
    REQUIRE(p.engine.restore_set(state));
    p.run(512);
    CHECK(p.held() == 0); // the latch isn't saved
    CHECK(p.engine.track_midi_fx(0).slots[0].params.values[A::source] == 4.0f);
    CHECK(p.engine.track_midi_fx_chain(0)->follows_mod());
}

TEST_CASE("arp MOD: changes while 16 tracks play don't allocate or lock",
          "[midi-fx][arp][arp-mod][engine][realtime][rt-guard]")
{
    if constexpr (audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        EngineConfig config = manual_config();
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        engine.prepare(rate, 128);
        REQUIRE(engine.set_modulator(0, free_lfo(LfoShape::square, 40.0f)) == ModResult::ok);
        REQUIRE(engine.set_modulator(1, held_env(0, true)) == ModResult::ok);
        REQUIRE(engine.set_modulator(2, steps({1.0f, 0.0f, 1.0f}, StepCount::three)) == ModResult::ok);
        for (std::size_t t = 0; t < engine.track_count(); ++t) {
            engine.publish(t, pun::test::sampler_snapshot(pun::test::dc_sample(0.01f, 480000), 60,
                                                          pun::test::instant_envelope()));
            REQUIRE(engine.set_track_midi_fx(t, 0, MidiFxType::arp));
            REQUIRE(engine.set_track_midi_fx(t, 1, MidiFxType::arp));
            REQUIRE(engine.set_track_midi_fx_param(t, t % 2, A::rate_mode, 1.0f));
            REQUIRE(engine.set_track_midi_fx_param(t, t % 2, A::source, static_cast<float>(t % 3)));
            ModAssignment a; // issue #304: both ARPs' Velocity
            a.modulator = static_cast<std::uint8_t>(t % 3);
            a.target = midi_fx_address(t, 0, A::velocity);
            a.from = -0.5f;
            REQUIRE(engine.assign_modulation(a) == ModResult::ok);
            a.modulator = 2;
            a.target.slot = 1;
            REQUIRE(engine.assign_modulation(a) == ModResult::ok);
        }
        std::uint64_t notes = 0;
        float l[128];
        float r[128];
        float* outputs[] = {l, r};
        for (std::size_t round = 0; round < 240; ++round) {
            const std::size_t t = round % engine.track_count();
            switch (round % 5) {
            case 0: (void)engine.set_track_midi_fx_param(t, 0, A::rate_mode, round % 2 == 0 ? 1.0f : 0.0f); break;
            case 1: (void)engine.set_track_midi_fx_param(t, 0, A::source, static_cast<float>(round % 4)); break;
            case 2: (void)engine.set_track_midi_fx_param(t, 1, A::latch, round % 2 == 0 ? 1.0f : 0.0f); break;
            case 3: (void)engine.set_track_midi_fx_bypass(t, round % 2 == 0); break;
            default: (void)engine.move_track_midi_fx(t, 0, 1); break;
            }
            const auto t8 = static_cast<std::uint8_t>(t);
            const auto pitch = static_cast<std::uint8_t>(58 + round % 5);
            REQUIRE(engine.push_command(Command::make_note_on(pitch, 0.8f, static_cast<std::uint32_t>(round % 90), t8)));
            REQUIRE(engine.push_command(Command::make_note_off(pitch, 900, t8)));
            if (round == 120) {
                REQUIRE(engine.panic());
            }
            engine.render(outputs, 2, round % 3 == 0 ? 77u : 128u);
            Event e{};
            while (engine.pop_event(e)) {
                notes += e.type == EventType::midi_fx_step ? 1u : 0u;
            }
        }
        CHECK(log.total() == 0);
        CHECK(notes > 0);
    } else {
        SUCCEED("guard compiled out in release builds");
    }
}

// ---- Velocity (issue #304) ----

TEST_CASE("arp velocity: scales each note, down to velocity 1", "[midi-fx][arp][arp-velocity]")
{
    const ModParamSpec* spec = midi_fx_mod_spec(MidiFxType::arp, A::velocity);
    REQUIRE(spec != nullptr);
    CHECK(spec->min == 0.0f);
    CHECK(spec->max == 1.0f);
    CHECK(midi_fx_mod_spec(MidiFxType::arp, A::rate_mode) == nullptr);
    CHECK(A::defaults().values[A::velocity] == 1.0f);

    Rig r;
    const auto next = [&r] {
        r.sub(0);
        r.sub(1);
        return r.sink.velocities.back();
    };
    r.key(60, true); // at 0.8
    CHECK(next() == 0.8f); // 100%: as played
    r.set(A::velocity, 0.5f);
    CHECK(std::abs(next() - 0.4f) < 1e-6f);
    CHECK(r.sink.steps.back().velocity == 51);
    r.set(A::velocity, 0.0f);
    CHECK(std::abs(next() - 1.0f / 127.0f) < 1e-6f);
    CHECK(r.sink.steps.back().velocity == 1);

    // The sum of the note's own moment, on the base, until the next one.
    r.set(A::velocity, 0.5f);
    CHECK(r.chain.arp_slots() == 1u);
    r.chain.set_arp_velocity(0, 0.25f);
    CHECK(std::abs(next() - 0.6f) < 1e-6f);
    r.chain.set_arp_velocity(0, -2.0f);
    CHECK(r.sink.steps.back().velocity == 76);
    CHECK(std::abs(next() - 1.0f / 127.0f) < 1e-6f);
    r.chain.set_arp_velocity(0, 0.0f);
    CHECK(std::abs(next() - 0.4f) < 1e-6f);
}

TEST_CASE("arp velocity: in SYNC a note takes its own step's value, on its exact frame",
          "[midi-fx][arp][arp-velocity][engine]")
{
    const std::array<float, 4> accents{1.0f, 0.25f, 0.75f, 0.5f};
    for (const std::uint32_t block : {64u, 512u, 77u, 500u}) { // 500: every step at 120 BPM is a block's first frame
        for (const double tempo : {120.0, 133.7}) {
            for (const bool selected : {false, true}) {
                CAPTURE(block, tempo, selected);
                Player plain(ModulatorSettings{}, block, tempo);
                plain.param(A::rate_mode, 0.0f);
                plain.key(60, true);
                plain.run(50000);

                Player p(steps({accents[0], accents[1], accents[2], accents[3]}, StepCount::four), block, tempo);
                p.param(A::rate_mode, 0.0f);
                p.param(A::velocity, 0.0f);
                p.accent(0, 0.0f, 1.0f, selected);
                p.key(60, true);
                p.run(50000);

                REQUIRE(p.velocities.size() >= 8);
                CHECK(p.on_frames == plain.on_frames);
                for (std::size_t i = 0; i < p.velocities.size(); ++i) {
                    CAPTURE(i);
                    CHECK(std::abs(static_cast<float>(p.velocities[i]) - 101.6f * accents[i % 4]) <= 0.6f);
                    CHECK(plain.velocities[i] == 102);
                }
            }
        }
    }
}

TEST_CASE("arp velocity: in MOD one STEP draws the rhythm, another the accents", "[midi-fx][arp][arp-velocity][engine]")
{
    const std::array<float, 8> accents{0.2f, 1.0f, 0.3f, 0.9f, 0.4f, 0.8f, 0.5f, 0.7f};
    for (const std::uint32_t block : {64u, 512u, 77u}) {
        CAPTURE(block);
        // Rises on steps 1, 3 and 6.
        Player p(steps({0.0f, 1.0f, 0.0f, 1.0f, 1.0f, 0.0f, 1.0f, 0.0f}, StepCount::eight), block);
        ModulatorSettings s = steps({}, StepCount::eight);
        for (std::size_t i = 0; i < accents.size(); ++i) {
            s.values[step_value_setting(i)] = accents[i];
        }
        p.mod(1, s);
        p.param(A::velocity, 0.0f);
        p.accent(1, 0.0f, 1.0f);
        p.key(60, true);
        p.run(16 * sixteenth);
        REQUIRE(p.velocities.size() == 6);
        const std::array<std::size_t, 3> rises{1, 3, 6};
        for (std::size_t i = 0; i < 6; ++i) {
            CAPTURE(i);
            CHECK(std::abs(static_cast<float>(p.velocities[i]) - 101.6f * accents[rises[i % 3]]) <= 0.6f);
        }
    }
}

TEST_CASE("arp velocity: every modulator type is read at the note's frame, and left as it was",
          "[midi-fx][arp][arp-velocity][engine]")
{
    // M1 on Velocity and, on both players, on the level of another track:
    // reading M1 at each note moves nothing in M1 itself.
    std::vector<ModulatorSettings> sources;
    sources.push_back(free_lfo(LfoShape::saw, 3.0f));
    sources.push_back(default_modulator_settings(ModType::lfo));
    sources.push_back(held_env(0));
    sources.back().values[at(EnvSetting::attack_ms)] = 90.0f;
    sources.push_back(default_modulator_settings(ModType::random));
    sources.back().values[at(RandomSetting::smoothing_ms)] = 40.0f;
    sources.push_back(steps({1.0f, 0.2f, 0.6f, 0.0f}, StepCount::four));
    sources.back().values[at(StepSetting::glide_ms)] = 30.0f;
    sources.push_back(sources.back());
    sources.back().values[at(GateSetting::on)] = 1.0f;
    sources.back().values[at(GateSetting::smooth_ms)] = 20.0f;
    sources.push_back(macro(0.5f));
    for (std::size_t i = 0; i < sources.size(); ++i) {
        for (const std::uint32_t block : {64u, 77u}) {
            CAPTURE(i, block);
            Player a(sources[i], block);
            Player b(sources[i], block);
            for (Player* p : {&a, &b}) {
                p->param(A::rate_mode, 0.0f);
                p->param(A::division, 3.0f);
                ModAssignment level;
                level.target = channel_address(0, ChannelParam::level);
                level.from = -0.5f;
                level.to = 0.0f;
                REQUIRE(p->engine.assign_modulation(level) == ModResult::ok);
            }
            b.accent(0, 0.0f, 1.0f); // on 100%: read, but nothing to add
            a.key(60, true, 10);
            b.key(60, true, 10);
            a.run(40000);
            b.run(40000);
            CHECK(a.velocities == b.velocities);
            CHECK(a.out == b.out);
        }
    }

    // A slow ramp: each note's velocity is the ramp at its frame.
    Player p(free_lfo(LfoShape::saw, 1.0f), 512);
    p.param(A::rate_mode, 0.0f);
    p.param(A::division, 3.0f);
    p.param(A::velocity, 0.0f);
    p.accent(0, 0.0f, 1.0f);
    p.key(60, true);
    p.run(47000);
    REQUIRE(p.velocities.size() == 16);
    for (std::size_t i = 0; i < p.velocities.size(); ++i) {
        const auto ramp = static_cast<float>(static_cast<double>(p.on_frames[i]) / rate);
        CHECK(std::abs(static_cast<float>(p.velocities[i]) - std::max(101.6f * ramp, 1.0f)) <= 0.6f);
    }
}

TEST_CASE("arp velocity: a removed assignment leaves the setting", "[midi-fx][arp][arp-velocity][engine]")
{
    Player p(macro(1.0f), 500);
    p.param(A::rate_mode, 0.0f);
    p.accent(0, 0.0f, -0.5f);
    p.key(60, true);
    p.run(sixteenth);
    CHECK(p.velocities == std::vector<int>{51});
    REQUIRE(p.engine.remove_modulation(0, midi_fx_address(0, 0, A::velocity)) == ModResult::ok);
    p.run(2 * sixteenth); // the next step is on the next block's first frame
    CHECK(p.velocities == std::vector<int>{51, 102, 102});
}
