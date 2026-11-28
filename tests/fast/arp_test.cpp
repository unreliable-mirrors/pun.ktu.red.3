// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The arpeggiator (issue #55, ADR 0059): a MIDI effect that plays the held
// notes one at a time on the grid. Mode (UP, DOWN, UP-DN, RANDOM, AS
// PLAYED), synced rate (1/4 to 1/32, straight / triplet / dotted), octaves,
// gate, swing, latch; step events for the UI; BYPASS pauses the latch,
// PANIC drops it.

#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/midi_fx.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <set>
#include <string>
#include <vector>

using pun::engine::ArpMidiEffect;
using pun::engine::Command;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::Event;
using pun::engine::EventType;
using pun::engine::MidiFxChain;
using pun::engine::MidiFxStep;
using pun::engine::MidiFxTime;
using pun::engine::MidiFxType;
using pun::engine::MidiNote;
using pun::engine::MidiNoteSink;
using pun::engine::ProjectSnapshot;

namespace {

constexpr double rate = 48000.0;
constexpr std::int64_t beat = 24000; // 120 BPM at 48 kHz
constexpr std::int64_t sixteenth = beat / 4;
using A = ArpMidiEffect;

// The grid at `now`: beat 0 at frame 0, 120 BPM.
MidiFxTime grid(std::int64_t now)
{
    MidiFxTime t;
    t.now = now;
    t.sample_rate = rate;
    t.beat_frames = static_cast<double>(beat);
    t.grid_beat = static_cast<double>(now) / static_cast<double>(beat);
    t.next_beat = (now + beat - 1) / beat;
    t.frames_to_next_beat = t.next_beat * beat - now;
    t.tempo_bpm = 120.0;
    return t;
}

struct Out {
    std::int64_t at;
    MidiNote note;
};

struct StepAt {
    std::int64_t at;
    std::size_t slot;
    MidiFxStep step;
};

struct Sink final : MidiNoteSink {
    std::array<int, 128> down{};
    std::vector<Out> log;
    std::vector<StepAt> steps;
    void midi_fx_out(const MidiNote& n, std::int64_t now) noexcept override
    {
        down[n.pitch] += n.on ? 1 : -1;
        log.push_back({now, n});
    }
    void midi_fx_step(std::size_t slot, const MidiFxStep& s, std::int64_t now) noexcept override
    {
        steps.push_back({now, slot, s});
    }
    [[nodiscard]] std::vector<std::uint8_t> ons() const
    {
        std::vector<std::uint8_t> v;
        for (const Out& o : log) {
            if (o.note.on) {
                v.push_back(o.note.pitch);
            }
        }
        return v;
    }
    [[nodiscard]] std::vector<std::int64_t> on_frames() const
    {
        std::vector<std::int64_t> v;
        for (const Out& o : log) {
            if (o.note.on) {
                v.push_back(o.at);
            }
        }
        return v;
    }
    [[nodiscard]] int sounding() const
    {
        int c = 0;
        for (const int d : down) {
            c += d;
        }
        return c;
    }
};

// A chain with an arp in slot 0, its parameters set and taken up.
struct Rig {
    MidiFxChain chain;
    Sink sink;
    std::int64_t now = 0;

    explicit Rig(std::initializer_list<std::pair<std::size_t, float>> params = {})
    {
        chain.prepare(rate);
        REQUIRE(chain.set(0, MidiFxType::arp));
        for (const auto& [i, v] : params) {
            REQUIRE(chain.set_param(0, i, v));
        }
        chain.sync(grid(0), sink);
    }
    A& arp() { return static_cast<A&>(*chain.unit(0)->effect); }
    void set(std::size_t i, float v)
    {
        REQUIRE(chain.set_param(0, i, v));
        chain.sync(grid(now), sink);
    }
    void key(std::uint8_t p, bool on, float v = 0.8f) { chain.note(MidiNote{p, on ? v : 0.0f, on}, grid(now), sink); }
    // Runs every event due before `until` (exclusive), at its frame.
    void run(std::int64_t until)
    {
        for (std::int64_t due = chain.next_due(); due < until; due = chain.next_due()) {
            REQUIRE(due >= now); // never in the past
            now = due;
            chain.advance(grid(now), sink);
        }
        now = until;
    }
};

std::vector<std::uint8_t> first(const std::vector<std::uint8_t>& v, std::size_t n)
{
    return {v.begin(), v.begin() + static_cast<std::ptrdiff_t>(std::min(n, v.size()))};
}

EngineConfig manual_config()
{
    EngineConfig config = pun::test::manual_pitch_cache({}, 12);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    return config;
}

// Renders `frames` frames in blocks of `size`, keeping the MIDI FX step events.
void render(Engine& engine, std::int64_t frames, std::uint32_t size, std::vector<Event>* steps = nullptr)
{
    std::vector<float> left(size);
    std::vector<float> right(size);
    for (std::int64_t done = 0; done < frames;) {
        const auto n = static_cast<std::uint32_t>(std::min<std::int64_t>(size, frames - done));
        float* outputs[] = {left.data(), right.data()};
        engine.render(outputs, 2, n);
        done += n;
        Event e{};
        while (engine.pop_event(e)) {
            if (steps != nullptr && e.type == EventType::midi_fx_step) {
                steps->push_back(e);
            }
        }
    }
}

} // namespace

TEST_CASE("arp: each mode's note order", "[midi-fx][arp]")
{
    const auto played = [](int mode, int octaves, std::vector<std::uint8_t> keys, std::size_t steps) {
        Rig r({{A::mode, static_cast<float>(mode)}, {A::octaves, static_cast<float>(octaves)}});
        r.now = 1000; // every key in before the first step
        for (const std::uint8_t k : keys) {
            r.key(k, true);
        }
        r.run(static_cast<std::int64_t>(steps + 1) * sixteenth); // steps 1 .. steps
        return r.sink.ons();
    };
    // Pressed G, C, E (67, 60, 64).
    const std::vector<std::uint8_t> gce{67, 60, 64};
    SECTION("UP: low to high, octave by octave")
    {
        CHECK(played(A::up, 2, gce, 8) == std::vector<std::uint8_t>{60, 64, 67, 72, 76, 79, 60, 64});
    }
    SECTION("DOWN: high to low")
    {
        CHECK(played(A::down, 2, gce, 8) == std::vector<std::uint8_t>{79, 76, 72, 67, 64, 60, 79, 76});
    }
    SECTION("UP-DN: the ends are not repeated")
    {
        CHECK(played(A::up_down, 2, gce, 12) ==
              std::vector<std::uint8_t>{60, 64, 67, 72, 76, 79, 76, 72, 67, 64, 60, 64});
        CHECK(played(A::up_down, 1, {60}, 3) == std::vector<std::uint8_t>{60, 60, 60});
        CHECK(played(A::up_down, 2, {60}, 4) == std::vector<std::uint8_t>{60, 72, 60, 72});
        CHECK(played(A::up_down, 1, {60, 64}, 4) == std::vector<std::uint8_t>{60, 64, 60, 64});
    }
    SECTION("AS PLAYED: the order the keys went down, octave by octave")
    {
        CHECK(played(A::as_played, 2, gce, 8) == std::vector<std::uint8_t>{67, 60, 64, 79, 72, 76, 67, 60});
    }
    SECTION("4 octaves; notes above 127 are left out")
    {
        CHECK(played(A::up, 4, {60}, 5) == std::vector<std::uint8_t>{60, 72, 84, 96, 60});
        CHECK(played(A::up, 4, {100}, 4) == std::vector<std::uint8_t>{100, 112, 124, 100});
    }
    SECTION("RANDOM: from the notes and octaves, seeded, reproducible")
    {
        const auto a = played(A::random, 2, gce, 200);
        const auto b = played(A::random, 2, gce, 200);
        CHECK(a == b);
        REQUIRE(a.size() == 200);
        const std::set<std::uint8_t> seen(a.begin(), a.end());
        CHECK(seen == std::set<std::uint8_t>{60, 64, 67, 72, 76, 79}); // every one, nothing else
        CHECK(a != played(A::up, 2, gce, 200));

        Rig r({{A::mode, static_cast<float>(A::random)}});
        r.arp().seed(12345);
        r.key(60, true);
        r.key(64, true);
        r.key(67, true);
        r.run(200 * sixteenth);
        CHECK(r.sink.ons() != first(a, 200)); // another seed, another sequence (one octave here anyway)
    }
    SECTION("a note joining keeps the pattern's place")
    {
        Rig r;
        r.key(60, true);
        r.key(67, true);
        r.run(2 * sixteenth);             // 60 67
        r.key(64, true);                  // joins: 60 64 67, next place 2
        r.run(4 * sixteenth);             // 67 60
        CHECK(r.sink.ons() == std::vector<std::uint8_t>{60, 67, 67, 60});
    }
}

TEST_CASE("arp: steps land on exact grid frames at every rate", "[midi-fx][arp]")
{
    struct Case {
        int division;
        int feel;
        std::int64_t step;
    };
    for (const Case c : {Case{0, 0, beat}, Case{1, 0, beat / 2}, Case{2, 0, beat / 4}, Case{3, 0, beat / 8},
                         Case{1, 1, beat / 3}, Case{3, 1, beat / 12}, Case{2, 2, beat * 3 / 8},
                         Case{0, 2, beat * 3 / 2}}) {
        Rig r({{A::division, static_cast<float>(c.division)}, {A::feel, static_cast<float>(c.feel)}});
        r.now = 1000; // between steps: the first sounds on the next one
        r.key(60, true);
        r.run(c.step * 9);
        const auto frames = r.sink.on_frames();
        REQUIRE(frames.size() == 8);
        for (std::size_t i = 0; i < frames.size(); ++i) {
            CHECK(frames[i] == c.step * static_cast<std::int64_t>(i + 1));
        }
    }
    // On a step's frame: at once, in the advance at that frame (after every
    // note of the frame is in, issue #153).
    Rig r;
    r.now = 2 * sixteenth;
    r.key(60, true);
    CHECK(r.chain.next_due() == 2 * sixteenth);
    r.run(2 * sixteenth + 1);
    REQUIRE(r.sink.on_frames() == std::vector<std::int64_t>{2 * sixteenth});
    CHECK(std::abs(ArpMidiEffect::step_beats(2, 1) * 3.0 - 0.5) < 1e-12);
    CHECK(std::string(ArpMidiEffect::division_name(3, 2)) == "1/32D");
}

TEST_CASE("arp: gate and swing", "[midi-fx][arp]")
{
    SECTION("gate is a fraction of the step; 1 is legato")
    {
        Rig r({{A::gate, 0.25f}});
        r.key(60, true);
        r.run(2 * sixteenth);
        REQUIRE(r.sink.log.size() == 4);
        CHECK(r.sink.log[0].at == 0);
        CHECK(r.sink.log[1].at == sixteenth / 4);
        CHECK_FALSE(r.sink.log[1].note.on);
        CHECK(r.sink.log[2].at == sixteenth);
        CHECK(r.sink.log[3].at == sixteenth + sixteenth / 4);

        Rig l({{A::gate, 1.0f}});
        l.key(60, true);
        l.key(64, true);
        l.run(2 * sixteenth + 1);
        // 60 on, then at the next step 60 off before 64 on, at one frame.
        REQUIRE(l.sink.log.size() >= 4);
        CHECK(l.sink.log[1].at == sixteenth);
        CHECK_FALSE(l.sink.log[1].note.on);
        CHECK(l.sink.log[2].at == sixteenth);
        CHECK(l.sink.log[2].note.on);
        CHECK(l.sink.log[2].note.pitch == 64);
    }
    SECTION("swing delays every second step; gate follows the swung length")
    {
        Rig r({{A::swing, 0.75f}, {A::gate, 0.5f}});
        r.key(60, true);
        r.run(4 * sixteenth + 1);
        CHECK(r.sink.on_frames() == std::vector<std::int64_t>{0, 9000, 12000, 21000, 24000});
        // Step 0 lasts 9000 frames, step 1 3000.
        REQUIRE(r.sink.log.size() >= 4);
        CHECK(r.sink.log[1].at == 4500);
        CHECK(r.sink.log[3].at == 10500);
        // Swing is clamped to 50..75%.
        Rig c({{A::swing, 0.9f}});
        c.key(60, true);
        c.run(2 * sixteenth);
        CHECK(c.sink.on_frames() == std::vector<std::int64_t>{0, 9000});
    }
}

TEST_CASE("arp: latch rules", "[midi-fx][arp]")
{
    SECTION("without latch, releasing every key stops it at the next step")
    {
        Rig r;
        r.key(60, true);
        r.key(64, true);
        r.run(sixteenth + 10);
        r.key(64, false); // leaves at once
        r.run(2 * sixteenth + 10);
        r.key(60, false);
        r.run(6 * sixteenth);
        CHECK(r.sink.ons() == std::vector<std::uint8_t>{60, 64, 60});
        CHECK(r.sink.sounding() == 0);
        REQUIRE_FALSE(r.sink.steps.empty());
        CHECK_FALSE(r.sink.steps.back().step.playing); // the strip goes dark
        CHECK(r.sink.steps.back().at == 3 * sixteenth);
    }
    SECTION("latched: keys after all were up replace, keys added join")
    {
        Rig r({{A::latch, 1.0f}});
        r.key(60, true);
        r.key(64, true);
        r.key(60, false);
        r.key(64, false);
        r.run(4 * sixteenth); // keeps playing with every key up
        CHECK(r.sink.ons() == std::vector<std::uint8_t>{60, 64, 60, 64});
        r.key(67, true); // all were up: replaces 60 64
        r.run(6 * sixteenth);
        r.key(69, true); // 67 still down: joins
        r.key(67, false);
        r.key(69, false);
        r.run(10 * sixteenth);
        CHECK(r.sink.ons() == std::vector<std::uint8_t>{60, 64, 60, 64, 67, 67, 69, 67, 69, 67});
        CHECK(r.arp().notes_held() == 2);

        // LATCH off with no key down: stops at the next step.
        // (now 60000: the next step's frame, not yet played)
        r.set(A::latch, 0.0f);
        r.run(14 * sixteenth);
        CHECK(r.sink.ons().size() == 10);
        CHECK(r.sink.sounding() == 0);
        CHECK(r.arp().notes_held() == 0);
    }
    SECTION("LATCH off keeps the keys still down")
    {
        Rig r({{A::latch, 1.0f}});
        r.key(60, true);
        r.key(64, true);
        r.key(64, false); // latched, 60 still down
        r.set(A::latch, 0.0f);
        r.run(4 * sixteenth);
        // Step 0 (at frame 0) had only 60; 64 was latched, and LATCH off drops it.
        CHECK(r.sink.ons() == std::vector<std::uint8_t>{60, 60, 60, 60});
    }
}

TEST_CASE("arp: BYPASS pauses the latch; PANIC drops it", "[midi-fx][arp]")
{
    Rig r({{A::latch, 1.0f}});
    r.key(60, true);
    r.key(64, true);
    r.key(60, false);
    r.key(64, false);
    r.run(sixteenth + 10); // 64 sounds (until 9000)
    REQUIRE(r.sink.ons() == std::vector<std::uint8_t>{60, 64});

    r.chain.set_bypass(true);
    r.chain.sync(grid(r.now), r.sink);
    CHECK(r.chain.running() == 0);
    CHECK(r.sink.sounding() == 0); // what the arp sent ended
    CHECK(r.arp().paused());
    CHECK(r.arp().notes_held() == 2);
    r.key(70, true); // straight through
    r.key(70, false);
    r.run(6 * sixteenth);
    CHECK(r.sink.ons() == std::vector<std::uint8_t>{60, 64, 70});

    r.chain.set_bypass(false);
    r.chain.sync(grid(r.now), r.sink); // at a step's frame: plays at once
    r.chain.advance(grid(r.now), r.sink);
    r.run(8 * sixteenth);
    CHECK(r.sink.ons() == std::vector<std::uint8_t>{60, 64, 70, 60, 64});
    CHECK(r.sink.on_frames().back() == 7 * sixteenth);

    // Paused again, then PANIC: the latch is gone when BYPASS comes off.
    r.chain.set_bypass(true);
    r.chain.sync(grid(r.now), r.sink);
    r.chain.panic(&r.sink, r.now);
    CHECK(r.arp().notes_held() == 0);
    CHECK_FALSE(r.arp().paused());
    r.chain.set_bypass(false);
    r.chain.sync(grid(r.now), r.sink);
    r.run(12 * sixteenth);
    CHECK(r.sink.ons().size() == 5);

    // Without latch, BYPASS is a reset as before (0095).
    Rig u;
    u.key(60, true);
    u.chain.set_bypass(true);
    u.chain.sync(grid(u.now), u.sink);
    CHECK(u.arp().notes_held() == 0);
    CHECK_FALSE(u.arp().paused());
}

TEST_CASE("arp: step events carry the step and the note", "[midi-fx][arp]")
{
    Rig r({{A::mode, static_cast<float>(A::up_down)}});
    r.now = 1000; // every key in before the first step
    r.key(60, true);
    r.key(64, true);
    r.key(67, true, 1.0f);
    r.run(6 * sixteenth);
    REQUIRE(r.sink.steps.size() == 5);
    const std::array<std::uint16_t, 5> index{0, 1, 2, 3, 0};
    const std::array<std::uint8_t, 5> pitch{60, 64, 67, 64, 60};
    for (std::size_t i = 0; i < 5; ++i) {
        const auto& s = r.sink.steps[i];
        CHECK(s.at == sixteenth * static_cast<std::int64_t>(i + 1));
        CHECK(s.slot == 0);
        CHECK(s.step.playing);
        CHECK(s.step.index == index[i]);
        CHECK(s.step.count == 4);
        CHECK(s.step.pitch == pitch[i]);
    }
    CHECK(r.sink.steps[2].step.velocity == 127);
    // Removing it says it stopped.
    REQUIRE(r.chain.remove(0));
    r.chain.sync(grid(r.now), r.sink);
    CHECK_FALSE(r.sink.steps.back().step.playing);
    CHECK(r.sink.sounding() == 3); // the keys still down sound straight through
}

TEST_CASE("arp: in the engine, steps on exact frames at any block size, and it keeps running on another track",
          "[midi-fx][arp][engine]")
{
    for (const std::uint32_t size : {7u, 64u, 500u}) {
        Engine engine(manual_config());
        engine.prepare(rate, size);
        REQUIRE(engine.set_track_midi_fx(0, 0, MidiFxType::arp));
        REQUIRE(engine.set_track_midi_fx_param(0, 0, A::latch, 1.0f));
        REQUIRE(engine.set_track_midi_fx_param(0, 0, A::feel, 1.0f)); // 1/16T: 4000 frames
        render(engine, 1000, size);
        REQUIRE(engine.push_command(Command::make_note_on(60, 0.8f, 0, 0)));
        REQUIRE(engine.push_command(Command::make_note_on(64, 0.8f, 0, 0)));
        render(engine, 100, size);
        REQUIRE(engine.push_command(Command::make_note_off(60, 0, 0)));
        REQUIRE(engine.push_command(Command::make_note_off(64, 0, 0)));
        std::vector<Event> steps;
        REQUIRE(engine.select_track(1)); // another track selected: track 0's arp runs on
        render(engine, 40000 - 1100, size, &steps);
        REQUIRE(steps.size() == 9); // frames 4000 .. 36000
        for (std::size_t i = 0; i < steps.size(); ++i) {
            const auto& s = steps[i].payload.midi_fx_step;
            CHECK(steps[i].sample_time == 4000 * static_cast<std::int64_t>(i + 1));
            CHECK(s.track == 0);
            CHECK(s.slot == 0);
            CHECK(s.playing);
            CHECK(s.pitch == (i % 2 == 0 ? 60 : 64));
        }
        CHECK(engine.dropped_events() == 0);

        // PANIC: the latch is off, the strip goes dark.
        REQUIRE(engine.panic());
        steps.clear();
        render(engine, 20000, size, &steps);
        REQUIRE(steps.size() == 1);
        CHECK_FALSE(steps[0].payload.midi_fx_step.playing);
    }
}

TEST_CASE("arp: 16 tracks x 4 arps changing while notes play don't allocate or lock",
          "[midi-fx][arp][engine][realtime][rt-guard]")
{
    if constexpr (pun::engine::audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        EngineConfig config = manual_config();
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        engine.prepare(rate, 128);
        for (std::size_t t = 0; t < engine.track_count(); ++t) {
            engine.publish(t, pun::test::sampler_snapshot(pun::test::dc_sample(0.01f, 480000), 60,
                                                          pun::test::instant_envelope()));
            for (std::size_t s = 0; s < 4; ++s) {
                REQUIRE(engine.set_track_midi_fx(t, s, MidiFxType::arp));
                REQUIRE(engine.set_track_midi_fx_param(t, s, A::division, 3.0f));
                REQUIRE(engine.set_track_midi_fx_param(t, s, A::mode, static_cast<float>(s + t) * 1.0f));
            }
        }
        std::uint64_t steps = 0;
        for (int round = 0; round < 60; ++round) {
            for (std::size_t t = 0; t < engine.track_count(); ++t) {
                const auto k = static_cast<std::size_t>(round * 5 + static_cast<int>(t) * 3);
                const std::size_t slot = k % 4;
                switch (k % 8) {
                case 0: (void)engine.set_track_midi_fx_param(t, slot, A::latch, (round & 1) != 0 ? 1.0f : 0.0f); break;
                case 1: (void)engine.set_track_midi_fx_param(t, slot, A::feel, static_cast<float>(k % 3)); break;
                case 2: (void)engine.set_track_midi_fx_param(t, slot, A::swing, 0.5f + 0.05f * static_cast<float>(k % 6)); break;
                case 3: (void)engine.set_track_midi_fx_bypass(t, (round & 2) != 0); break;
                case 4: (void)engine.set_track_midi_fx_param(t, slot, A::octaves, static_cast<float>(1 + k % 4)); break;
                case 5: (void)engine.set_track_midi_fx_on(t, slot, (round & 1) == 0); break;
                case 6: (void)engine.move_track_midi_fx(t, slot, slot == 3 ? -1 : 1); break;
                default: (void)engine.set_track_midi_fx_param(t, slot, A::gate, 0.1f * static_cast<float>(1 + k % 10)); break;
                }
                const auto t8 = static_cast<std::uint8_t>(t);
                const auto pitch = static_cast<std::uint8_t>(55 + (k % 9));
                REQUIRE(engine.push_command(Command::make_note_on(pitch, 0.8f, static_cast<std::uint32_t>(k % 300), t8)));
                REQUIRE(engine.push_command(Command::make_note_off(pitch, static_cast<std::uint32_t>(300 + k % 200), t8)));
            }
            if (round == 30) {
                REQUIRE(engine.panic());
            }
            std::vector<Event> s;
            render(engine, 4 * 128, 128, &s);
            steps += s.size();
        }
        CHECK(log.total() == 0);
        CHECK(steps > 0);
        CHECK(engine.dropped_events() == 0);
    } else {
        SUCCEED("guard compiled out in release builds");
    }
}

TEST_CASE("arp: through a tempo change, steps stay on the grid", "[midi-fx][arp][engine]")
{
    // 1/8 dotted (3/4 beat) and 1/32 triplet with swing, 120 -> 133 BPM: a
    // beat no longer a whole number of frames long. Every step on a whole
    // beat lands on that beat's frame (the grid's beat events).
    for (const std::uint32_t size : {13u, 256u}) {
        Engine engine(manual_config());
        engine.prepare(rate, size);
        REQUIRE(engine.set_track_midi_fx(0, 0, MidiFxType::arp));
        REQUIRE(engine.set_track_midi_fx_param(0, 0, A::division, 1.0f));
        REQUIRE(engine.set_track_midi_fx_param(0, 0, A::feel, 2.0f));
        REQUIRE(engine.set_track_midi_fx(1, 0, MidiFxType::arp));
        REQUIRE(engine.set_track_midi_fx_param(1, 0, A::division, 3.0f));
        REQUIRE(engine.set_track_midi_fx_param(1, 0, A::feel, 1.0f));
        REQUIRE(engine.set_track_midi_fx_param(1, 0, A::swing, 0.6f));
        REQUIRE(engine.push_command(Command::make_note_on(60, 0.8f, 0, 0)));
        REQUIRE(engine.push_command(Command::make_note_on(60, 0.8f, 0, 1)));
        std::vector<std::int64_t> beats;
        std::vector<std::int64_t> steps0;
        std::vector<std::int64_t> steps1;
        std::vector<float> left(size);
        std::vector<float> right(size);
        bool tempo = false;
        for (std::int64_t done = 0; done < 9 * beat;) {
            if (!tempo && done >= 30000) {
                REQUIRE(engine.push_command(Command::make_set_tempo(133.0)));
                tempo = true;
            }
            float* outputs[] = {left.data(), right.data()};
            engine.render(outputs, 2, size);
            done += size;
            Event e{};
            while (engine.pop_event(e)) {
                if (e.type == EventType::beat) {
                    beats.push_back(e.sample_time);
                } else if (e.type == EventType::midi_fx_step) {
                    (e.payload.midi_fx_step.track == 0 ? steps0 : steps1).push_back(e.sample_time);
                }
            }
        }
        REQUIRE(beats.size() >= 9);
        const auto on_beat = [&](std::int64_t f) { return std::find(beats.begin(), beats.end(), f) != beats.end(); };
        // 1/8D: steps 0, 4, 8, ... sit on beats 0, 3, 6, ...
        REQUIRE(steps0.size() >= 9);
        for (std::size_t i = 0; i < steps0.size(); i += 4) {
            CHECK(on_beat(steps0[i]));
        }
        CHECK(beats[2] - beats[1] == 24000);
        CHECK(beats[6] - beats[5] != 24000); // the new tempo
        // 1/32T: 12 a beat; each beat's first step on its frame, and every
        // step strictly inside its beat in order.
        REQUIRE(steps1.size() >= 12 * 8);
        for (std::size_t b = 0; b < 8; ++b) {
            CHECK(on_beat(steps1[b * 12]));
        }
        CHECK(std::is_sorted(steps1.begin(), steps1.end()));
        CHECK(std::adjacent_find(steps1.begin(), steps1.end()) == steps1.end());
    }
}
