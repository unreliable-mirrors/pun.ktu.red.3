// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// CHORD then ARP (issue #153): with the chorder in a slot before the
// arpeggiator, one key in gives the arp the chord's notes, and it steps
// through every one of them, in its order and at its rate. For each chord
// shape (CUSTOM too), with the chain built in different ways (+ ADD order,
// MOVE, duplicates, ON / OFF, BYPASS), on the chain itself and through the
// engine from a key and from a clip. The other orders (ARP then CHORD,
// OFFSET anywhere) keep working.

#include "support/test_samples.hpp"

#include <pun/engine/clip.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/midi_fx.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <set>
#include <vector>

using pun::engine::ArpMidiEffect;
using pun::engine::ChorderMidiEffect;
using pun::engine::ClipContents;
using pun::engine::ClipId;
using pun::engine::ClipNote;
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
using pun::engine::OffsetMidiEffect;
using pun::engine::TransportAction;

namespace {

constexpr double rate = 48000.0;
constexpr std::int64_t beat = 24000; // 120 BPM at 48 kHz
constexpr std::int64_t sixteenth = beat / 4;
using A = ArpMidiEffect;
using C = ChorderMidiEffect;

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

struct Sink final : MidiNoteSink {
    std::array<int, 128> down{};
    std::vector<std::pair<std::int64_t, MidiNote>> log;
    void midi_fx_out(const MidiNote& n, std::int64_t now) noexcept override
    {
        down[n.pitch] += n.on ? 1 : -1;
        log.emplace_back(now, n);
    }
    [[nodiscard]] std::vector<std::uint8_t> ons() const
    {
        std::vector<std::uint8_t> v;
        for (const auto& [at, n] : log) {
            if (n.on) {
                v.push_back(n.pitch);
            }
        }
        return v;
    }
    [[nodiscard]] std::vector<std::int64_t> on_frames() const
    {
        std::vector<std::int64_t> v;
        for (const auto& [at, n] : log) {
            if (n.on) {
                v.push_back(at);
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

struct Rig {
    MidiFxChain chain;
    Sink sink;
    std::int64_t now = 0;
    Rig() { chain.prepare(rate); }
    void sync() { chain.sync(grid(now), sink); }
    void key(std::uint8_t p, bool on) { chain.note(MidiNote{p, on ? 0.8f : 0.0f, on}, grid(now), sink); }
    void run(std::int64_t until)
    {
        for (std::int64_t due = chain.next_due(); due < until; due = chain.next_due()) {
            REQUIRE(due >= now);
            now = due;
            chain.advance(grid(now), sink);
        }
        now = until;
    }
};

// The chord's pitches on `key`, ascending.
std::vector<std::uint8_t> chord_of(int shape, std::uint32_t custom, std::uint8_t key)
{
    std::array<int, C::max_notes> iv{};
    const std::size_t n = C::intervals(shape, custom, 0, C::voicing_close, iv);
    std::vector<std::uint8_t> v;
    for (std::size_t i = 0; i < n; ++i) {
        v.push_back(static_cast<std::uint8_t>(key + iv[i]));
    }
    return v;
}

// `pattern` repeated to `n` notes.
std::vector<std::uint8_t> cycle(const std::vector<std::uint8_t>& pattern, std::size_t n)
{
    std::vector<std::uint8_t> v;
    for (std::size_t i = 0; i < n; ++i) {
        v.push_back(pattern[i % pattern.size()]);
    }
    return v;
}

constexpr std::uint32_t custom_mask = (1u << 2) | (1u << 6) | (1u << 9) | (1u << 13); // 0 3 7 10 14: a minor 9th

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

// The pitches of the voices held (not released) on `track`.
std::vector<std::uint8_t> held_voices(const Engine& engine, std::size_t track)
{
    std::vector<std::uint8_t> notes;
    for (std::size_t s = 0; s < engine.voices().voice_count(); ++s) {
        const auto v = engine.voices().info(s, pun::engine::SoundSlot::a);
        if (v.zone == track && (v.stage == pun::engine::AmpEnvelope::Stage::attack ||
                                v.stage == pun::engine::AmpEnvelope::Stage::decay ||
                                v.stage == pun::engine::AmpEnvelope::Stage::sustain)) {
            notes.push_back(v.note);
        }
    }
    return notes;
}

std::vector<std::uint8_t> step_pitches(const std::vector<Event>& steps, std::size_t slot)
{
    std::vector<std::uint8_t> v;
    for (const Event& e : steps) {
        const auto& s = e.payload.midi_fx_step;
        if (s.slot == slot && s.playing) {
            v.push_back(s.pitch);
        }
    }
    return v;
}

} // namespace

TEST_CASE("chord then arp: one key, the arp steps through every chord note, for each shape", "[midi-fx][arp][chorder]")
{
    for (int shape = 0; shape < C::shape_count; ++shape) {
        for (const std::int64_t start : {std::int64_t{0}, std::int64_t{1000}}) { // on a step, and between steps
            for (const int mode : {int{A::up}, int{A::down}, int{A::as_played}}) {
                INFO("shape " << C::shape_name(shape) << ", key at " << start << ", mode " << A::mode_name(mode));
                Rig r;
                REQUIRE(r.chain.set(0, MidiFxType::chord));
                REQUIRE(r.chain.set(1, MidiFxType::arp));
                REQUIRE(r.chain.set_param(0, C::shape, static_cast<float>(shape)));
                REQUIRE(r.chain.set_param(0, C::custom, static_cast<float>(custom_mask)));
                REQUIRE(r.chain.set_param(1, A::mode, static_cast<float>(mode)));
                r.sync();
                REQUIRE(r.chain.running() == 2);
                r.run(start);
                r.key(48, true);
                const std::int64_t first = (start + sixteenth - 1) / sixteenth * sixteenth;
                auto chord = chord_of(shape, custom_mask, 48);
                if (mode == A::down) {
                    std::reverse(chord.begin(), chord.end());
                }
                const std::size_t steps = chord.size() * 3;
                r.run(first + static_cast<std::int64_t>(steps) * sixteenth - 1);
                CHECK(r.sink.ons() == cycle(chord, steps));
                std::vector<std::int64_t> frames;
                for (std::size_t i = 0; i < steps; ++i) {
                    frames.push_back(first + static_cast<std::int64_t>(i) * sixteenth);
                }
                CHECK(r.sink.on_frames() == frames);
                CHECK(r.sink.sounding() <= 1); // one note at a time
                r.key(48, false);
                r.run(r.now + beat);
                CHECK(r.sink.sounding() == 0);
                CHECK(r.chain.held_total(0) == 0);
                CHECK(r.chain.held_total(2) == 0);
            }
        }
    }
}

TEST_CASE("arp: keys played together on a step's frame all join its first step", "[midi-fx][arp]")
{
    // No CHORD: a clip's chord on a beat (or keys together) is the same case.
    Rig r;
    REQUIRE(r.chain.set(0, MidiFxType::arp));
    REQUIRE(r.chain.set_param(0, A::mode, static_cast<float>(A::down)));
    r.sync();
    r.run(beat);
    r.key(60, true);
    r.key(64, true);
    r.key(67, true);
    CHECK(r.sink.log.empty()); // the step waits for the advance at this frame
    CHECK(r.chain.next_due() == beat);
    r.run(beat + 4 * sixteenth - 1);
    CHECK(r.sink.ons() == std::vector<std::uint8_t>{67, 64, 60, 67});
    CHECK(r.sink.on_frames() == std::vector<std::int64_t>{beat, beat + sixteenth, beat + 2 * sixteenth,
                                                          beat + 3 * sixteenth});
}

TEST_CASE("chord then arp: a strummed chord, a 1/8 rate, two octaves", "[midi-fx][arp][chorder]")
{
    Rig r;
    REQUIRE(r.chain.set(0, MidiFxType::chord));
    REQUIRE(r.chain.set(1, MidiFxType::arp));
    REQUIRE(r.chain.set_param(0, C::shape, static_cast<float>(C::shape_7th)));
    REQUIRE(r.chain.set_param(0, C::strum, 20.0f)); // 960 frames between notes: all in before the next step
    REQUIRE(r.chain.set_param(1, A::division, 1.0f)); // 1/8: 12000 frames
    REQUIRE(r.chain.set_param(1, A::octaves, 2.0f));
    r.sync();
    r.key(60, true);
    r.run(8 * 12000 + 1);
    // The first step plays the root (the rest still strumming in), then the pattern goes on.
    CHECK(r.sink.ons() == std::vector<std::uint8_t>{60, 64, 67, 70, 72, 76, 79, 82, 60});
}

TEST_CASE("chord then arp: built in any order, moved, duplicated, OFF and ON, BYPASS", "[midi-fx][arp][chorder]")
{
    const auto chord = chord_of(C::shape_maj, 0, 60); // 60 64 67
    const auto check_arps_chord = [&](Rig& r, std::size_t from_step) {
        // The 6 steps from grid step `from_step` on: the chord's notes, one per step.
        const std::int64_t first = static_cast<std::int64_t>(from_step) * sixteenth;
        r.run(first + 6 * sixteenth - 1);
        std::vector<std::uint8_t> ons;
        std::vector<std::int64_t> frames;
        for (const auto& [at, n] : r.sink.log) {
            if (n.on && at >= first) {
                ons.push_back(n.pitch);
                frames.push_back(at);
            }
        }
        REQUIRE(ons.size() == 6);
        CHECK(std::set<std::uint8_t>(ons.begin(), ons.end()) == std::set<std::uint8_t>(chord.begin(), chord.end()));
        CHECK(std::vector<std::uint8_t>(ons.begin() + 3, ons.end()) ==
              std::vector<std::uint8_t>(ons.begin(), ons.begin() + 3)); // a pattern of 3
        for (std::size_t i = 0; i < frames.size(); ++i) {
            CHECK(frames[i] == first + static_cast<std::int64_t>(i) * sixteenth);
        }
    };

    SECTION("ARP added first, CHORD after, then moved before it")
    {
        Rig r;
        REQUIRE(r.chain.set(0, MidiFxType::arp));
        REQUIRE(r.chain.set(1, MidiFxType::chord));
        r.sync();
        r.key(60, true);
        r.run(2 * sixteenth - 1);
        // ARP then CHORD: each step a chord.
        CHECK(r.sink.ons() == std::vector<std::uint8_t>{60, 64, 67, 60, 64, 67});
        REQUIRE(r.chain.move(1, -1)); // CHORD into slot 0
        r.sync();
        check_arps_chord(r, 2);
    }
    SECTION("with the key held: CHORD added in front of a running ARP")
    {
        Rig r;
        REQUIRE(r.chain.set(1, MidiFxType::arp));
        r.sync();
        r.key(60, true);
        r.run(sixteenth);
        REQUIRE(r.chain.set(0, MidiFxType::chord));
        r.sync();
        check_arps_chord(r, 1);
    }
    SECTION("CHORD OFF then ON; BYPASS on and off")
    {
        Rig r;
        REQUIRE(r.chain.set(0, MidiFxType::chord));
        REQUIRE(r.chain.set(1, MidiFxType::arp));
        r.sync();
        r.key(60, true);
        check_arps_chord(r, 0);
        REQUIRE(r.chain.set_on(0, false));
        r.sync();
        const std::size_t before = r.sink.log.size();
        r.run(r.now + 3 * sixteenth);
        for (std::size_t i = before; i < r.sink.log.size(); ++i) {
            if (r.sink.log[i].second.on) {
                CHECK(r.sink.log[i].second.pitch == 60); // just the key
            }
        }
        REQUIRE(r.chain.set_on(0, true));
        r.sync();
        check_arps_chord(r, static_cast<std::size_t>(r.now / sixteenth + 1));
        r.chain.set_bypass(true);
        r.sync();
        r.chain.set_bypass(false);
        r.sync();
        check_arps_chord(r, static_cast<std::size_t>(r.now / sixteenth + 1));
    }
    SECTION("a duplicated CHORD, then the ARP")
    {
        Rig r;
        REQUIRE(r.chain.set(0, MidiFxType::chord));
        REQUIRE(r.chain.set(1, MidiFxType::arp));
        REQUIRE(r.chain.set_param(0, C::shape, static_cast<float>(C::shape_power))); // 0 7, twice: 0 7 14
        REQUIRE(r.chain.duplicate(0));
        REQUIRE(r.chain.status().slots[2].type == MidiFxType::arp);
        r.sync();
        r.key(60, true);
        r.run(4 * sixteenth - 1);
        CHECK(r.sink.ons() == std::vector<std::uint8_t>{60, 67, 74, 60});
    }
    SECTION("OFFSET before, between and after")
    {
        for (std::size_t at = 0; at < 3; ++at) {
            INFO("OFFSET in slot " << at);
            Rig r;
            std::size_t s = 0;
            const auto put = [&](MidiFxType t) {
                if (s == at) {
                    REQUIRE(r.chain.set(s, MidiFxType::offset));
                    REQUIRE(r.chain.set_param(s, OffsetMidiEffect::offset, 12.0f));
                    ++s;
                }
                REQUIRE(r.chain.set(s++, t));
            };
            put(MidiFxType::chord);
            put(MidiFxType::arp);
            if (at == 2) {
                REQUIRE(r.chain.set(2, MidiFxType::offset));
                REQUIRE(r.chain.set_param(2, OffsetMidiEffect::offset, 12.0f));
            }
            r.sync();
            REQUIRE(r.chain.running() == 3);
            r.key(48, true);
            r.run(6 * sixteenth - 1);
            CHECK(r.sink.ons() == std::vector<std::uint8_t>{60, 64, 67, 60, 64, 67});
        }
    }
}

TEST_CASE("chord then arp: in the engine, from a key and from a clip", "[midi-fx][arp][chorder][engine]")
{
    for (const std::uint32_t size : {64u, 500u}) {
        INFO("block " << size);
        Engine engine(manual_config());
        engine.prepare(rate, size);
        engine.publish(0, pun::test::sampler_snapshot(pun::test::dc_sample(0.25f, 480000), 60,
                                                     pun::test::instant_envelope()));
        REQUIRE(engine.set_track_midi_fx(0, 0, MidiFxType::chord));
        REQUIRE(engine.set_track_midi_fx(0, 1, MidiFxType::arp));
        REQUIRE(engine.set_track_midi_fx_param(0, 0, C::shape, static_cast<float>(C::shape_7th)));
        render(engine, 1000, size);
        std::vector<Event> steps;
        REQUIRE(engine.push_command(Command::make_note_on(60, 0.8f, 0, 0)));
        // The instrument sounds one chord note per step, in the first half
        // of each (gate 0.5).
        std::vector<std::uint8_t> heard;
        render(engine, sixteenth, size, &steps); // the key at 1000: to 1000 frames into step 1
        for (int s = 0; s < 8; ++s) {
            const auto v = held_voices(engine, 0);
            REQUIRE(v.size() == 1);
            heard.push_back(v[0]);
            render(engine, sixteenth, size, &steps);
        }
        CHECK(heard == std::vector<std::uint8_t>{60, 64, 67, 70, 60, 64, 67, 70});
        REQUIRE(steps.size() >= 8);
        steps.resize(8);
        CHECK(step_pitches(steps, 1) == std::vector<std::uint8_t>{60, 64, 67, 70, 60, 64, 67, 70});
        REQUIRE(engine.push_command(Command::make_note_off(60, 0, 0)));
        render(engine, beat, size);
        CHECK(engine.track_midi_fx_chain(0)->held_total(0) == 0);
        CHECK(engine.track_midi_fx_chain(0)->held_total(2) == 0);

        // A clip on track 1, through CHORD then ARP.
        REQUIRE(engine.set_track_midi_fx(1, 0, MidiFxType::chord));
        REQUIRE(engine.set_track_midi_fx(1, 1, MidiFxType::arp));
        REQUIRE(engine.set_track_midi_fx_param(1, 0, C::shape, static_cast<float>(C::shape_min)));
        REQUIRE(engine.set_track_midi_fx_param(1, 1, A::mode, static_cast<float>(A::down))); // from the top: the whole chord is in at the bar line
        ClipContents c;
        c.beats = 4;
        ClipNote n;
        n.pitch = 57;
        n.start = 0;
        n.length = 3840;
        n.velocity = 100;
        c.notes = {n};
        const ClipId id = engine.clip_store().create(c);
        REQUIRE(engine.push_command(Command::make_transport(TransportAction::start)));
        REQUIRE(engine.push_command(Command::make_play_clip(1, id)));
        steps.clear();
        render(engine, 4 * beat * 2, size, &steps); // up to 2 bars: the clip starts at the next bar line
        std::vector<std::uint8_t> track1;
        for (const Event& e : steps) {
            if (e.payload.midi_fx_step.track == 1 && e.payload.midi_fx_step.playing) {
                track1.push_back(e.payload.midi_fx_step.pitch);
            }
        }
        REQUIRE(track1.size() >= 6);
        track1.resize(6);
        CHECK(track1 == std::vector<std::uint8_t>{64, 60, 57, 64, 60, 57});
    }
}
