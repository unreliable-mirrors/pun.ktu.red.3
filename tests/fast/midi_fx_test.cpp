// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// MIDI FX (issue #54, ADR 0059): a chain of up to 4 MIDI effects per track
// between its notes (live and clip) and its instrument. ON / OFF per slot,
// BYPASS, reorder, duplicates; sample accurate and grid synced; the
// played-notes buffer keeps the notes before the chain; every note the
// chain sends gets its note off through every change and PANIC. Tested with
// the pass-through test effect (transpose, grid delay).

#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/clip.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/midi_fx.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <random>
#include <vector>

using pun::engine::ClipContents;
using pun::engine::ClipId;
using pun::engine::ClipNote;
using pun::engine::Command;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::Event;
using pun::engine::MidiFxChain;
using pun::engine::MidiFxTime;
using pun::engine::MidiFxType;
using pun::engine::MidiNote;
using pun::engine::MidiNoteOut;
using pun::engine::MidiNoteSink;
using pun::engine::PassThroughMidiEffect;
using pun::engine::ProjectSnapshot;
using pun::engine::TransportAction;

namespace {

constexpr double rate = 48000.0;
constexpr std::uint32_t block = 128;
constexpr MidiFxType test_fx = MidiFxType::pass_through;
constexpr auto transpose = PassThroughMidiEffect::transpose;
constexpr auto delay = PassThroughMidiEffect::delay;

EngineConfig manual_config()
{
    EngineConfig config = pun::test::manual_pitch_cache({}, 12);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    return config;
}

std::unique_ptr<ProjectSnapshot> dc_instrument(float value)
{
    return pun::test::sampler_snapshot(pun::test::dc_sample(value, 480000), 60, pun::test::instant_envelope());
}

// Renders `blocks` blocks of `size` frames (mono sum: left only) into `out`.
void render(Engine& engine, std::vector<float>& out, std::size_t blocks, std::uint32_t size = block)
{
    std::vector<float> right(size);
    for (std::size_t b = 0; b < blocks; ++b) {
        const std::size_t at = out.size();
        out.resize(at + size);
        float* outputs[] = {out.data() + at, right.data()};
        engine.render(outputs, 2, size);
        Event e{};
        while (engine.pop_event(e)) {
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

ClipNote clip_note(std::uint8_t pitch, pun::engine::ClipTick start, pun::engine::ClipTick length)
{
    ClipNote n;
    n.pitch = pitch;
    n.start = start;
    n.length = length;
    n.velocity = 100;
    return n;
}

// The instrument side for a chain on its own: like the voice pool, a note
// off releases its pitch; every event is logged.
struct PoolSink final : MidiNoteSink {
    std::array<bool, 128> down{};
    std::vector<std::pair<std::int64_t, MidiNote>> log;
    void midi_fx_out(const MidiNote& n, std::int64_t now) noexcept override
    {
        down[n.pitch] = n.on;
        log.emplace_back(now, n);
    }
    [[nodiscard]] int down_count() const
    {
        int c = 0;
        for (const bool d : down) {
            c += d ? 1 : 0;
        }
        return c;
    }
};

MidiFxTime at(std::int64_t now)
{
    MidiFxTime t;
    t.now = now;
    t.beat_frames = 24000.0;
    return t;
}

MidiNote on(std::uint8_t p, float v = 0.8f) { return MidiNote{p, v, true}; }
MidiNote off(std::uint8_t p) { return MidiNote{p, 0.0f, false}; }

// Runs the chain's pending events up to `until` (exclusive).
void run_until(MidiFxChain& chain, PoolSink& sink, std::int64_t until)
{
    for (std::int64_t due = chain.next_due(); due < until; due = chain.next_due()) {
        chain.advance(at(due), sink);
    }
}

PassThroughMidiEffect& effect(MidiFxChain& chain, std::size_t slot)
{
    return static_cast<PassThroughMidiEffect&>(*chain.unit(slot)->effect);
}

} // namespace

TEST_CASE("midi fx: the test effect passes, transposes and delays notes on the grid", "[midi-fx]")
{
    PassThroughMidiEffect fx;
    MidiNoteOut out;
    pun::engine::MidiFxParams p{};
    fx.set_params(p);
    fx.note(on(60, 0.5f), at(100), out);
    REQUIRE(out.size() == 1);
    CHECK(out[0].pitch == 60);
    CHECK(out[0].velocity == 0.5f);
    CHECK(out[0].on);
    CHECK(fx.next_due() == pun::engine::midi_fx_never);

    // A transpose change while held: the note off follows its note on.
    p.values[transpose] = 7.0f;
    fx.set_params(p);
    out.clear();
    fx.note(off(60), at(200), out);
    REQUIRE(out.size() == 1);
    CHECK(out[0].pitch == 60);
    CHECK_FALSE(out[0].on);
    out.clear();
    fx.note(on(60), at(300), out);
    REQUIRE(out.size() == 1);
    CHECK(out[0].pitch == 67);

    // A quarter of a beat later (6000 frames at 120 BPM, 48 kHz).
    p.values[delay] = 0.25f;
    fx.set_params(p);
    out.clear();
    fx.note(off(60), at(1000), out); // after its note on: delayed too
    fx.note(on(62), at(1000), out);
    CHECK(out.size() == 0);
    CHECK(fx.next_due() == 7000);
    fx.advance(at(6999), out);
    CHECK(out.size() == 0);
    fx.advance(at(7000), out);
    REQUIRE(out.size() == 2);
    CHECK(out[0].pitch == 67); // in the order they came in
    CHECK_FALSE(out[0].on);
    CHECK(out[1].pitch == 69);
    CHECK(fx.next_due() == pun::engine::midi_fx_never);

    // Pushed off the keyboard: nothing, nor its note off.
    p.values[transpose] = 100.0f;
    p.values[delay] = 0.0f;
    fx.set_params(p);
    out.clear();
    fx.note(on(40), at(8000), out);
    fx.note(off(40), at(8001), out);
    CHECK(out.size() == 0);

    fx.note(on(10), at(9000), out);
    fx.reset();
    CHECK(fx.pending() == 0);
    out.clear();
    fx.note(off(10), at(9001), out); // forgotten
    CHECK(out.size() == 0);
}

TEST_CASE("midi fx: slots fill, empty, duplicate and move on the control side", "[midi-fx]")
{
    MidiFxChain chain;
    CHECK_FALSE(chain.set(4, test_fx));
    CHECK_FALSE(chain.remove(0));
    CHECK_FALSE(chain.set_on(0, false));
    CHECK_FALSE(chain.duplicate(0));
    REQUIRE(chain.set(0, test_fx));
    REQUIRE(chain.set_param(0, transpose, 5.0f));
    CHECK_FALSE(chain.set_param(0, transpose, std::nanf("")));
    CHECK_FALSE(chain.set_param(0, pun::engine::midi_fx_param_count, 1.0f));
    REQUIRE(chain.set_on(0, false));
    const auto first = chain.unit(0);

    // Duplicate: a copy right after, with its settings and its own effect.
    REQUIRE(chain.duplicate(0));
    auto s = chain.status();
    CHECK(s.slots[1].type == test_fx);
    CHECK_FALSE(s.slots[1].on);
    CHECK(s.slots[1].params.values[transpose] == 5.0f);
    CHECK(chain.unit(1) != first);
    CHECK(chain.unit(1)->effect != nullptr);

    // A duplicate shifts the effects after it into the first empty slot.
    REQUIRE(chain.set(3, test_fx));
    const auto last = chain.unit(3);
    REQUIRE(chain.duplicate(0)); // 0, copy, old 1, empty, 3 -> slot 2 takes old 1
    CHECK(chain.unit(3) == last);
    CHECK_FALSE(chain.duplicate(0)); // no empty slot after it

    // MOVE swaps with the neighbour; not past the ends.
    REQUIRE(chain.move(0, 1));
    CHECK(chain.unit(1) == first);
    CHECK_FALSE(chain.move(0, -1));
    CHECK_FALSE(chain.move(3, 1));
    CHECK_FALSE(chain.move(1, 2));

    // Replace, remove, none empties.
    REQUIRE(chain.set(1, test_fx));
    CHECK(chain.unit(1) != first);
    REQUIRE(chain.remove(1));
    CHECK(chain.status().slots[1].type == MidiFxType::none);
    REQUIRE(chain.set(3, MidiFxType::none));
    CHECK(chain.unit(3) == nullptr);
    chain.set_bypass(true);
    CHECK(chain.status().bypass);
    (void)chain.collect();
}

TEST_CASE("midi fx: an empty chain, OFF, BYPASS and default effects are identical to no chain",
          "[midi-fx][engine]")
{
    // Live notes on two tracks and a clip on track 1, notes inside blocks.
    const auto scene = [](auto setup) {
        Engine engine(manual_config());
        engine.prepare(rate, block);
        pun::engine::AmpEnvelopeSettings amp;
        amp.attack_seconds = 0.004;
        amp.decay_seconds = 0.03;
        amp.sustain_level = 0.7f;
        amp.release_seconds = 0.02;
        engine.publish(0, pun::test::sampler_snapshot(pun::test::sine_sample(220.0, rate, 2.0, 0.4), 60, amp));
        engine.publish(1, pun::test::sampler_snapshot(pun::test::sine_sample(330.0, rate, 2.0, 0.3), 60, amp));
        ClipContents c;
        c.beats = 4;
        c.notes = {clip_note(60, 0, 480), clip_note(60, 960, 300), clip_note(60, 2000, 900)};
        const ClipId id = engine.clip_store().create(c);
        setup(engine);
        std::vector<float> out;
        render(engine, out, 2);
        REQUIRE(engine.push_command(Command::make_transport(TransportAction::start)));
        REQUIRE(engine.push_command(Command::make_play_clip(1, id)));
        Command on0 = Command::make_note_on(60, 0.9f, 37, 0);
        Command on1 = Command::make_note_on(60, 0.7f, 90, 0);
        REQUIRE(engine.push_command(on0));
        REQUIRE(engine.push_command(on1));
        render(engine, out, 700);
        REQUIRE(engine.push_command(Command::make_note_off(60, 11, 0)));
        render(engine, out, 700);
        return out;
    };
    const std::vector<float> reference = scene([](Engine&) {});
    float peak = 0.0f;
    for (const float v : reference) {
        peak = std::max(peak, std::fabs(v));
    }
    REQUIRE(peak > 0.1f);

    SECTION("four default effects on each track")
    {
        CHECK(scene([](Engine& e) {
                  for (std::size_t t = 0; t < 2; ++t) {
                      for (std::size_t s = 0; s < 4; ++s) {
                          REQUIRE(e.set_track_midi_fx(t, s, test_fx));
                      }
                  }
              }) == reference);
    }
    SECTION("effects that change the notes, OFF")
    {
        CHECK(scene([](Engine& e) {
                  for (std::size_t t = 0; t < 2; ++t) {
                      for (std::size_t s = 0; s < 4; ++s) {
                          REQUIRE(e.set_track_midi_fx(t, s, test_fx));
                          REQUIRE(e.set_track_midi_fx_param(t, s, transpose, 3.0f));
                          REQUIRE(e.set_track_midi_fx_param(t, s, delay, 0.1f));
                          REQUIRE(e.set_track_midi_fx_on(t, s, false));
                      }
                  }
              }) == reference);
    }
    SECTION("effects that change the notes, BYPASS")
    {
        CHECK(scene([](Engine& e) {
                  for (std::size_t t = 0; t < 2; ++t) {
                      for (std::size_t s = 0; s < 4; ++s) {
                          REQUIRE(e.set_track_midi_fx(t, s, test_fx));
                          REQUIRE(e.set_track_midi_fx_param(t, s, transpose, -2.0f));
                          REQUIRE(e.set_track_midi_fx_param(t, s, delay, 0.3f));
                      }
                      REQUIRE(e.set_track_midi_fx_bypass(t, true));
                  }
              }) == reference);
    }
    SECTION("an effect that changes the notes is heard (the scene is sensitive)")
    {
        CHECK(scene([](Engine& e) {
                  REQUIRE(e.set_track_midi_fx(1, 0, test_fx));
                  REQUIRE(e.set_track_midi_fx_param(1, 0, delay, 0.01f));
              }) != reference);
    }
}

TEST_CASE("midi fx: live and clip notes go through the chain; the played notes are kept before it",
          "[midi-fx][engine]")
{
    Engine engine(manual_config());
    engine.set_master_limit_on(false);
    engine.prepare(rate, block);
    engine.publish(0, dc_instrument(0.25f));
    engine.publish(1, dc_instrument(0.25f));
    REQUIRE(engine.set_track_midi_fx(0, 0, test_fx));
    REQUIRE(engine.set_track_midi_fx(0, 2, test_fx));
    REQUIRE(engine.set_track_midi_fx_param(0, 0, transpose, 5.0f));
    REQUIRE(engine.set_track_midi_fx_param(0, 2, transpose, 7.0f)); // in series: +12
    std::vector<float> out;
    render(engine, out, 1);
    CHECK(engine.track_midi_fx_chain(0)->running() == 2);

    REQUIRE(engine.push_command(Command::make_note_on(60, 1.0f, 0, 0)));
    render(engine, out, 1);
    CHECK(held_voices(engine, 0) == std::vector<std::uint8_t>{72});
    const auto played = engine.notes_played(0, -1.0e9, 1.0e9);
    REQUIRE(played.size() == 1);
    CHECK(played[0].pitch == 60); // as played

    // A clip on track 1, through its chain.
    REQUIRE(engine.set_track_midi_fx(1, 0, test_fx));
    REQUIRE(engine.set_track_midi_fx_param(1, 0, transpose, -12.0f));
    ClipContents c;
    c.beats = 4;
    c.notes = {clip_note(64, 0, 3840)};
    const ClipId id = engine.clip_store().create(c);
    REQUIRE(engine.push_command(Command::make_transport(TransportAction::start)));
    REQUIRE(engine.push_command(Command::make_play_clip(1, id)));
    REQUIRE(engine.select_track(1)); // un-cached keys play live on the selected track only
    render(engine, out, 800); // past the first bar line (2 s at most), within the 1-bar note
    CHECK(held_voices(engine, 1) == std::vector<std::uint8_t>{52});
    CHECK(engine.notes_played(1, -1.0e9, 1.0e9).empty()); // clip notes are not recorded
    REQUIRE(engine.select_track(0));

    // OFF on one: the held note moves to what the chain makes of it now.
    REQUIRE(engine.set_track_midi_fx_on(0, 2, false));
    render(engine, out, 1);
    CHECK(held_voices(engine, 0) == std::vector<std::uint8_t>{65});
    // Removing the other: the held key plays as is.
    REQUIRE(engine.remove_track_midi_fx(0, 0));
    render(engine, out, 1);
    CHECK(held_voices(engine, 0) == std::vector<std::uint8_t>{60});
    REQUIRE(engine.push_command(Command::make_note_off(60, 0, 0)));
    render(engine, out, 1);
    CHECK(held_voices(engine, 0).empty());
    CHECK(engine.track_midi_fx_chain(0)->held_total(0) == 0);
}

TEST_CASE("midi fx: a delayed note sounds at its exact frame on the grid, at any block size", "[midi-fx][engine]")
{
    for (const std::uint32_t size : {7u, 64u, 128u, 500u}) {
        CAPTURE(size);
        Engine engine(manual_config());
        engine.set_master_limit_on(false);
        engine.prepare(rate, 512);
        engine.publish(0, dc_instrument(0.5f));
        REQUIRE(engine.set_track_midi_fx(0, 0, test_fx));
        REQUIRE(engine.set_track_midi_fx(0, 1, test_fx));
        REQUIRE(engine.set_track_midi_fx_param(0, 0, delay, 0.25f)); // 6000 frames at 120 BPM
        REQUIRE(engine.set_track_midi_fx_param(0, 1, delay, 0.125f)); // 3000 more
        std::vector<float> out;
        render(engine, out, 1, size); // takes the chain up
        const auto start = static_cast<std::uint32_t>(out.size());
        REQUIRE(engine.push_command(Command::make_note_on(60, 1.0f, 1000, 0)));
        render(engine, out, 1, size);
        REQUIRE(engine.push_command(Command::make_note_off(60, 20000 - size, 0)));
        render(engine, out, (40000 + size - 1) / size, size);
        // On at start + 1000 + 9000, off at start + 20000 + 9000.
        for (std::size_t i = start; i < out.size(); ++i) {
            const bool sounding = i >= start + 10000 && i < start + 29000;
            CAPTURE(i);
            REQUIRE((out[i] != 0.0f) == sounding);
        }
    }
}

TEST_CASE("midi fx: note offs balance through chain changes", "[midi-fx]")
{
    SECTION("removing an effect ends the notes it holds; pending ones are dropped")
    {
        MidiFxChain chain;
        PoolSink sink;
        REQUIRE(chain.set(0, test_fx));
        REQUIRE(chain.set_param(0, transpose, 7.0f));
        chain.sync(at(0), sink);
        chain.note(on(60), at(10), sink);
        REQUIRE(chain.set(1, test_fx));
        REQUIRE(chain.set_param(1, delay, 1.0f));
        chain.sync(at(100), sink); // the delay joins: 67 ends, comes back a beat later
        CHECK_FALSE(sink.down[67]);
        CHECK(chain.next_due() == 100 + 24000);
        chain.note(on(64), at(200), sink);
        REQUIRE(chain.remove(1));
        chain.sync(at(300), sink);
        CHECK(chain.next_due() == pun::engine::midi_fx_never); // nothing left waiting
        CHECK(sink.down[67]);
        CHECK(sink.down[71]);
        REQUIRE(chain.remove(0));
        chain.sync(at(400), sink);
        CHECK(sink.down[60]);
        CHECK(sink.down[64]);
        CHECK(sink.down_count() == 2);
        chain.note(off(60), at(500), sink);
        chain.note(off(64), at(500), sink);
        CHECK(sink.down_count() == 0);
        (void)chain.collect();
    }

    SECTION("random notes and edits: nothing hangs, every output note ends")
    {
        for (unsigned seed = 1; seed <= 20; ++seed) {
            CAPTURE(seed);
            std::mt19937 rng(seed);
            MidiFxChain chain;
            PoolSink sink;
            std::array<int, 128> keys{}; // held at the input
            std::int64_t now = 0;
            const auto pick = [&](int n) { return static_cast<int>(rng() % static_cast<unsigned>(n)); };
            for (int step = 0; step < 400; ++step) {
                now += pick(3000);
                run_until(chain, sink, now);
                const int what = pick(20);
                const auto slot = static_cast<std::size_t>(pick(4));
                if (what < 10) {
                    const auto p = static_cast<std::uint8_t>(48 + pick(8));
                    if (keys[p] > 0 && pick(2) == 0) {
                        --keys[p];
                        chain.note(off(p), at(now), sink);
                    } else {
                        ++keys[p];
                        chain.note(on(p), at(now), sink);
                    }
                    continue;
                }
                switch (what) {
                case 10: (void)chain.set(slot, test_fx); break;
                case 11: (void)chain.remove(slot); break;
                case 12: (void)chain.duplicate(slot); break;
                case 13: (void)chain.move(slot, pick(2) == 0 ? -1 : 1); break;
                case 14: (void)chain.set_on(slot, pick(2) == 0); break;
                case 15: chain.set_bypass(pick(3) == 0); break;
                case 16: (void)chain.set_param(slot, transpose, static_cast<float>(pick(13) - 6)); break;
                case 17: (void)chain.set_param(slot, delay, static_cast<float>(pick(3)) * 0.125f); break;
                case 18: chain.panic(); keys.fill(0); for (bool& d : sink.down) { d = false; } break; // as the engine
                default: break;
                }
                chain.sync(at(now), sink); // the next block
            }
            // Every key up, every pending event out.
            for (std::size_t p = 0; p < 128; ++p) {
                while (keys[p] > 0) {
                    --keys[p];
                    chain.note(off(static_cast<std::uint8_t>(p)), at(now), sink);
                }
            }
            run_until(chain, sink, pun::engine::midi_fx_never);
            CHECK(sink.down_count() == 0);
            CHECK(chain.held_total(0) == 0);
            CHECK(chain.held_total(chain.running()) == 0);
            CHECK(chain.dropped() == 0);
            (void)chain.collect();
        }
    }
}

TEST_CASE("midi fx: PANIC drops held and pending notes and calls every effect's panic", "[midi-fx][engine][panic]")
{
    Engine engine(manual_config());
    engine.set_master_limit_on(false);
    engine.prepare(rate, block);
    engine.publish(0, dc_instrument(0.5f));
    REQUIRE(engine.set_track_midi_fx(0, 0, test_fx));
    REQUIRE(engine.set_track_midi_fx_param(0, 0, delay, 0.5f)); // 12000 frames
    std::vector<float> out;
    render(engine, out, 1);
    REQUIRE(engine.push_command(Command::make_note_on(60, 1.0f, 0, 0)));
    render(engine, out, 10);
    MidiFxChain& chain = *engine.track_midi_fx_chain(0);
    CHECK(chain.next_due() != pun::engine::midi_fx_never);
    REQUIRE(engine.panic());
    const std::size_t from = out.size();
    render(engine, out, 200); // past where the delayed note would have sounded
    CHECK(chain.next_due() == pun::engine::midi_fx_never);
    CHECK(effect(chain, 0).panics() == 1);
    CHECK(chain.held_total(0) == 0);
    for (std::size_t i = from; i < out.size(); ++i) {
        REQUIRE(out[i] == 0.0f);
    }
    // The key's own note off later changes nothing; a new note plays (delayed).
    REQUIRE(engine.push_command(Command::make_note_off(60, 0, 0)));
    REQUIRE(engine.push_command(Command::make_note_on(62, 1.0f, 0, 0)));
    render(engine, out, 100);
    CHECK(held_voices(engine, 0) == std::vector<std::uint8_t>{62});
}

TEST_CASE("midi fx: 16 tracks x 4 effects changing while notes and clips play don't allocate or lock",
          "[midi-fx][engine][realtime][rt-guard]")
{
    if constexpr (pun::engine::audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        EngineConfig config = manual_config();
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        engine.prepare(rate, block);
        ClipContents c;
        c.beats = 4;
        c.notes = {clip_note(60, 0, 240), clip_note(62, 480, 240), clip_note(64, 960, 960)};
        const ClipId id = engine.clip_store().create(c);
        REQUIRE(engine.push_command(Command::make_transport(TransportAction::start)));
        for (std::size_t t = 0; t < engine.track_count(); ++t) {
            engine.publish(t, dc_instrument(0.01f * static_cast<float>(t + 1)));
            if (t % 2 == 0) {
                REQUIRE(engine.push_command(Command::make_play_clip(static_cast<std::uint8_t>(t), id)));
            }
            for (std::size_t s = 0; s < 4; ++s) {
                REQUIRE(engine.set_track_midi_fx(t, s, test_fx));
                REQUIRE(engine.set_track_midi_fx_param(t, s, delay, 0.0625f * static_cast<float>(s)));
            }
        }
        std::vector<float> out;
        for (int round = 0; round < 80; ++round) {
            for (std::size_t t = 0; t < engine.track_count(); ++t) {
                const auto k = static_cast<std::size_t>(round * 5 + static_cast<int>(t) * 3);
                const std::size_t slot = k % 4;
                switch (k % 7) {
                case 0: (void)engine.move_track_midi_fx(t, slot, slot == 3 ? -1 : 1); break;
                case 1: (void)engine.remove_track_midi_fx(t, slot); break;
                case 2: (void)engine.set_track_midi_fx(t, slot, test_fx); break;
                case 3: (void)engine.duplicate_track_midi_fx(t, slot); break;
                case 4: (void)engine.set_track_midi_fx_on(t, slot, (round & 1) != 0); break;
                case 5: (void)engine.set_track_midi_fx_param(t, slot, transpose, static_cast<float>(k % 5)); break;
                default: (void)engine.set_track_midi_fx_bypass(t, (round & 2) != 0); break;
                }
                const auto t8 = static_cast<std::uint8_t>(t);
                const auto pitch = static_cast<std::uint8_t>(55 + (k % 9));
                REQUIRE(engine.push_command(Command::make_note_on(pitch, 0.8f, static_cast<std::uint32_t>(k % 300), t8)));
                REQUIRE(engine.push_command(Command::make_note_off(pitch, static_cast<std::uint32_t>(300 + k % 200), t8)));
            }
            if (round == 40) {
                REQUIRE(engine.panic());
            }
            render(engine, out, 4);
        }
        CHECK(log.total() == 0);
        for (const float v : out) {
            REQUIRE(std::isfinite(v));
        }
    } else {
        SUCCEED("guard compiled out in release builds");
    }
}
