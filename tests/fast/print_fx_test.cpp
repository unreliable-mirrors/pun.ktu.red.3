// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// PRINT FX (issue #446, ADR 0469): a clip through its track's MIDI FX into
// a new clip. The offline print (midi_fx_print.hpp): ARP, CHORD, OFFSET as
// heard, its length (the passes until the output repeats, at most 4), the
// modulators, determinism, SPEECH's TEXT. The engine (Engine::print_midi_fx):
// the print takes the clip's place on the track and in its scene slot at
// the clip's next loop start, the printed effects OFF, GLIDE as it was,
// every other use keeping the original; UNDO; and the print played with the
// effects OFF sounds as the clip did through them.

#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/clip.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/midi_fx.hpp>
#include <pun/engine/midi_fx_print.hpp>
#include <pun/engine/mod_matrix.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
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
using pun::engine::MidiFxChainStatus;
using pun::engine::MidiFxPrint;
using pun::engine::MidiFxPrintSetup;
using pun::engine::MidiFxType;
using pun::engine::ModAssignment;
using pun::engine::ModResult;
using pun::engine::ModType;
using pun::engine::no_clip;
using pun::engine::OffsetMidiEffect;
using pun::engine::PrintFxStatus;
using pun::engine::SceneContents;
using pun::engine::SceneId;
using pun::engine::TransportAction;

namespace {

using A = ArpMidiEffect;
using C = ChorderMidiEffect;

constexpr double rate = 48000.0;
constexpr std::int64_t beat = 24000; // 120 BPM at 48 kHz
constexpr std::int64_t bar = 4 * beat;

template <typename E>
constexpr std::size_t at(E e) noexcept
{
    return static_cast<std::size_t>(e);
}

ClipNote note(std::uint8_t pitch, std::uint32_t start, std::uint32_t length, std::uint8_t velocity = 100)
{
    ClipNote n;
    n.pitch = pitch;
    n.start = start;
    n.length = length;
    n.velocity = velocity;
    return n;
}

// C3 E3 G3 held over a 1-bar clip.
ClipContents chord_clip()
{
    ClipContents c;
    c.name = "RIFF";
    c.beats = 4;
    c.notes = {note(60, 0, 3840), note(64, 0, 3840), note(67, 0, 3840)};
    return c;
}

MidiFxChainStatus chain_of(MidiFxType type)
{
    MidiFxChainStatus s;
    s.slots[0].type = type;
    s.slots[0].on = true;
    s.slots[0].params = pun::engine::default_midi_fx_params(type);
    return s;
}

std::vector<std::uint8_t> pitches(const ClipContents& c)
{
    std::vector<std::uint8_t> v;
    for (const ClipNote& n : c.notes) {
        v.push_back(n.pitch);
    }
    return v;
}

EngineConfig manual_config()
{
    EngineConfig config = pun::test::manual_pitch_cache({}, 12);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    return config;
}

void render(Engine& engine, std::int64_t frames, std::vector<float>* out = nullptr, std::uint32_t size = 256)
{
    std::vector<float> left(size);
    std::vector<float> right(size);
    for (std::int64_t done = 0; done < frames;) {
        const auto n = static_cast<std::uint32_t>(std::min<std::int64_t>(size, frames - done));
        float* outputs[] = {left.data(), right.data()};
        engine.render(outputs, 2, n);
        if (out != nullptr) {
            out->insert(out->end(), left.begin(), left.begin() + n);
        }
        done += n;
        Event e{};
        while (engine.pop_event(e)) {
        }
    }
}

struct Rig {
    Engine engine{manual_config()};
    Rig()
    {
        engine.prepare(rate, 256);
        for (std::size_t t = 0; t < 2; ++t) {
            engine.publish(t, pun::test::sampler_snapshot(pun::test::sine_sample(220.0, rate, 20.0, 0.25), 60,
                                                         pun::test::instant_envelope()));
        }
        run(256);
    }
    std::int64_t done = 0; // frames rendered: the grid's bar lines fall on whole bars of them
    void run(std::int64_t frames, std::vector<float>* out = nullptr)
    {
        render(engine, frames, out);
        done += frames;
    }
    // Up to the grid's next bar line: a transport started here starts here.
    void to_bar() { run((bar - done % bar) % bar); }
};

} // namespace

TEST_CASE("print fx: an ARP over a held chord prints one bar, the pattern starting over each pass",
          "[print-fx][arp]")
{
    // The clip's keys all let go at its end and come back at its start: the
    // ARP starts its pattern over each pass, so one pass is what repeats.
    const MidiFxPrint p = pun::engine::print_midi_fx(chord_clip(), chain_of(MidiFxType::arp), MidiFxPrintSetup{});
    CHECK(p.passes == 1);
    CHECK(p.slots == 1u);
    CHECK_FALSE(p.modulated);
    CHECK(p.contents.beats == 4);
    REQUIRE(p.contents.notes.size() == 16);
    for (std::size_t s = 0; s < 16; ++s) {
        const ClipNote& n = p.contents.notes[s];
        CHECK(n.start == s * 240);  // 1/16
        CHECK(n.length == 120);     // Gate 50%
        CHECK(n.velocity == 100);
        CHECK(n.pitch == std::array<std::uint8_t, 3>{60, 64, 67}[s % 3]);
    }
}

TEST_CASE("print fx: an ARP whose steps fall elsewhere each pass prints until it repeats", "[print-fx][arp]")
{
    // 3 notes at 1/16 dotted over a 1-bar clip: the steps fall 1/32 later on
    // each pass, back on the bar line after 3 bars (32 steps).
    MidiFxChainStatus chain = chain_of(MidiFxType::arp);
    chain.slots[0].params.values[A::feel] = 2.0f;
    const MidiFxPrint p = pun::engine::print_midi_fx(chord_clip(), chain, MidiFxPrintSetup{});
    CHECK(p.passes == 3);
    CHECK(p.contents.beats == 12);
    REQUIRE(p.contents.notes.size() == 32);
    CHECK(p.contents.notes[0].start == 0);
    CHECK(p.contents.notes[11].start == 3840 + 120); // pass 2 starts 1/32 late, from the pattern's start
    CHECK(p.contents.notes[11].pitch == 60);
    CHECK(p.contents.notes[22].start == 2 * 3840 + 240);
    CHECK(p.contents.notes[0].length == 180); // half of a dotted 1/16

    // RANDOM never repeats: 4 passes, the most.
    chain.slots[0].params.values[A::feel] = 0.0f;
    chain.slots[0].params.values[A::mode] = static_cast<float>(A::random);
    const MidiFxPrint r = pun::engine::print_midi_fx(chord_clip(), chain, MidiFxPrintSetup{});
    CHECK(r.passes == 4);
    CHECK(r.contents.beats == 16);
    CHECK(r.contents.notes.size() == 64);

    // ... and never past the longest clip.
    ClipContents long_clip = chord_clip();
    long_clip.beats = 100;
    const MidiFxPrint l = pun::engine::print_midi_fx(long_clip, chain, MidiFxPrintSetup{});
    CHECK(l.passes == 2);
    CHECK(l.contents.beats == 200);
}

TEST_CASE("print fx: CHORD and OFFSET print their notes", "[print-fx][chord][offset]")
{
    ClipContents clip;
    clip.beats = 4;
    clip.notes = {note(48, 0, 480, 90), note(50, 960, 240, 70)};
    clip.text = "HELLO THERE"; // SPEECH: the print keeps the clip's TEXT

    const MidiFxPrint c = pun::engine::print_midi_fx(clip, chain_of(MidiFxType::chord), MidiFxPrintSetup{});
    CHECK(c.passes == 1);
    CHECK(c.contents.text == "HELLO THERE");
    CHECK(pitches(c.contents) == std::vector<std::uint8_t>{48, 52, 55, 50, 54, 57});
    for (std::size_t i = 0; i < 3; ++i) {
        CHECK(c.contents.notes[i].start == 0);
        CHECK(c.contents.notes[i].length == 480);
        CHECK(c.contents.notes[i].velocity == 90);
        CHECK(c.contents.notes[3 + i].start == 960);
        CHECK(c.contents.notes[3 + i].length == 240);
        CHECK(c.contents.notes[3 + i].velocity == 70);
    }

    // A strum of a 1/16 between notes, MIN, DOWN.
    MidiFxChainStatus strum = chain_of(MidiFxType::chord);
    strum.slots[0].params.values[C::shape] = static_cast<float>(C::shape_min);
    strum.slots[0].params.values[C::strum_sync] = 3.0f;
    strum.slots[0].params.values[C::strum_dir] = static_cast<float>(C::dir_down);
    // A key let go before its strum is done drops the notes not yet out:
    // the second key's third note (at its end) isn't heard, nor printed.
    ClipContents keys;
    keys.beats = 4;
    keys.notes = {note(48, 0, 1920), note(50, 1920, 480)};
    const MidiFxPrint s = pun::engine::print_midi_fx(keys, strum, MidiFxPrintSetup{});
    REQUIRE(s.contents.notes.size() == 5);
    CHECK(s.contents.notes[0].pitch == 55);
    CHECK(s.contents.notes[0].start == 0);
    CHECK(s.contents.notes[0].length == 1920);
    CHECK(s.contents.notes[1].pitch == 51);
    CHECK(s.contents.notes[1].start == 240);
    CHECK(s.contents.notes[1].length == 1680);
    CHECK(s.contents.notes[2].pitch == 48);
    CHECK(s.contents.notes[2].start == 480);
    CHECK(s.contents.notes[3].pitch == 57);
    CHECK(s.contents.notes[3].start == 1920);
    CHECK(s.contents.notes[4].pitch == 53);
    CHECK(s.contents.notes[4].start == 2160);

    MidiFxChainStatus offset = chain_of(MidiFxType::offset);
    offset.slots[0].params.values[OffsetMidiEffect::offset] = 7.0f;
    const MidiFxPrint o = pun::engine::print_midi_fx(clip, offset, MidiFxPrintSetup{});
    CHECK(pitches(o.contents) == std::vector<std::uint8_t>{55, 57});
    CHECK(o.contents.notes[0].length == 480);

    // CHORD then OFFSET then GLIDE: GLIDE is left out (it stays live).
    MidiFxChainStatus three = chain_of(MidiFxType::chord);
    three.slots[1] = offset.slots[0];
    three.slots[2].type = MidiFxType::glide;
    three.slots[2].on = true;
    three.slots[2].params = pun::engine::default_midi_fx_params(MidiFxType::glide);
    const MidiFxPrint t = pun::engine::print_midi_fx(clip, three, MidiFxPrintSetup{});
    CHECK(t.slots == 3u);
    CHECK(pitches(t.contents) == std::vector<std::uint8_t>{55, 59, 62, 57, 61, 64});

    // Nothing prints with no printable effect ON, or under BYPASS.
    MidiFxChainStatus glide_only;
    glide_only.slots[0] = three.slots[2];
    CHECK(pun::engine::print_midi_fx(clip, glide_only, MidiFxPrintSetup{}).passes == 0);
    MidiFxChainStatus off = chain_of(MidiFxType::arp);
    off.slots[0].on = false;
    CHECK(pun::engine::midi_fx_print_slots(off) == 0u);
    MidiFxChainStatus bypassed = chain_of(MidiFxType::arp);
    bypassed.bypass = true;
    CHECK(pun::engine::midi_fx_print_slots(bypassed) == 0u);
}

TEST_CASE("print fx: a modulated Gate prints as it moves, the same every time", "[print-fx][arp][modulation]")
{
    Rig rig;
    Engine& engine = rig.engine;
    REQUIRE(engine.set_track_midi_fx(0, 0, MidiFxType::arp));
    // A square LFO at 1 Hz on the ARP's Gate: a half second long, a half short.
    pun::engine::ModulatorSettings lfo = pun::engine::default_modulator_settings(ModType::lfo);
    lfo.values[at(pun::engine::LfoSetting::shape)] = static_cast<float>(pun::engine::LfoShape::square);
    lfo.values[at(pun::engine::LfoSetting::rate_mode)] = static_cast<float>(pun::engine::LfoRateMode::free);
    lfo.values[at(pun::engine::LfoSetting::free_hz)] = 1.0f;
    REQUIRE(engine.set_modulator(0, lfo) == ModResult::ok);
    ModAssignment a;
    a.modulator = 0;
    a.target = pun::engine::midi_fx_address(0, 0, A::gate);
    a.from = -0.4f;
    a.to = 0.4f;
    REQUIRE(engine.assign_modulation(a) == ModResult::ok);

    MidiFxPrintSetup setup;
    setup.bank = &engine.modulation();
    setup.track = 0;
    setup.track_count = engine.track_count();
    const MidiFxChainStatus chain = engine.track_midi_fx(0);
    const MidiFxPrint p = pun::engine::print_midi_fx(chord_clip(), chain, setup);
    CHECK(p.modulated);
    REQUIRE(p.contents.notes.size() >= 16);
    std::set<std::uint32_t> lengths;
    for (const ClipNote& n : p.contents.notes) {
        lengths.insert(n.length);
    }
    CHECK(lengths.size() >= 2); // the gate moved
    // One take: printed again, the same.
    const MidiFxPrint again = pun::engine::print_midi_fx(chord_clip(), chain, setup);
    CHECK(again.contents == p.contents);
    CHECK(again.passes == p.passes);
    // Unmodulated, it's the plain print.
    const MidiFxPrint plain = pun::engine::print_midi_fx(chord_clip(), chain, MidiFxPrintSetup{});
    CHECK_FALSE(plain.modulated);
    CHECK(plain.contents != p.contents);
}

TEST_CASE("print fx: the print takes the clip's place on its track and scene slot at the loop start",
          "[print-fx][engine]")
{
    Rig rig;
    Engine& engine = rig.engine;
    REQUIRE(engine.set_track_midi_fx(0, 0, MidiFxType::arp));
    REQUIRE(engine.set_track_midi_fx(0, 1, MidiFxType::glide));
    const ClipId clip = engine.clip_store().create(chord_clip());
    SceneContents sc;
    sc.slots = {clip, clip};
    sc.beats = 4;
    const SceneId one = engine.create_scene(sc);
    const SceneId two = engine.create_scene(sc);
    REQUIRE(engine.launch_scene(one, pun::engine::LaunchQuantize::immediate));
    REQUIRE(engine.push_command(Command::make_transport(TransportAction::start)));
    rig.run(bar + beat); // into the second pass
    REQUIRE(engine.track_clip(0).playing == clip);

    const pun::engine::ClipsPart before = engine.capture_clips();
    const auto r = engine.print_midi_fx(0);
    REQUIRE(r.status == PrintFxStatus::done);
    CHECK(r.original == clip);
    CHECK(r.passes == 1);
    CHECK(r.slots == 1u);
    CHECK(r.scene == one);
    CHECK(r.waits);
    const auto printed = engine.clip_store().get(r.printed);
    REQUIRE(printed != nullptr);
    CHECK(printed->name() == "RIFF PRINT");
    CHECK(printed->notes().size() == 16);

    // This scene's slot holds the print; the other scene, and the other
    // track, keep the original.
    CHECK(engine.scene_store().get(one)->slot(0) == r.printed);
    CHECK(engine.scene_store().get(one)->slot(1) == clip);
    CHECK(engine.scene_store().get(two)->slot(0) == clip);
    CHECK(engine.current_track_clip(0).playing == r.printed); // as the control thread will see it

    // Until the loop start the original plays through the ARP.
    rig.run(2 * beat);
    CHECK(engine.track_clip(0).playing == clip);
    CHECK(engine.track_midi_fx(0).slots[0].on);
    rig.run(beat + 512); // past the bar line
    CHECK(engine.track_clip(0).playing == r.printed);
    CHECK(engine.track_clip(1).playing == clip);
    CHECK_FALSE(engine.track_midi_fx(0).slots[0].on); // the ARP printed: OFF
    CHECK(engine.track_midi_fx(0).slots[1].on);        // GLIDE as it was
    CHECK(engine.track_midi_fx(0).slots[1].type == MidiFxType::glide);
    CHECK(engine.clip_store().get(clip) != nullptr);   // the original is kept

    // UNDO (the set's clips part): the original back in both places, the
    // ARP ON.
    std::vector<ClipId> let_go;
    REQUIRE(engine.restore_clips(engine.capture_clips(), before, let_go));
    CHECK(let_go == std::vector<ClipId>{r.printed});
    CHECK(engine.scene_store().get(one)->slot(0) == clip);
    CHECK(engine.track_midi_fx(0).slots[0].on);
    rig.run(512);
    CHECK(engine.track_clip(0).playing == clip);
    CHECK(engine.let_go_clip(r.printed) == Engine::ClipLetGo::gone);
    CHECK(engine.clip_store().get(r.printed) == nullptr); // the print let go
}

TEST_CASE("print fx: stopped, the print lands at once; undone before it lands, it never does", "[print-fx][engine]")
{
    Rig rig;
    Engine& engine = rig.engine;
    REQUIRE(engine.set_track_midi_fx(0, 0, MidiFxType::chord));
    const ClipId clip = engine.clip_store().create(chord_clip());
    REQUIRE(engine.launch_clip(0, clip));
    rig.run(512);
    REQUIRE(engine.track_clip(0).pending == clip); // waits for the transport

    const pun::engine::ClipsPart unprinted = engine.capture_clips();
    std::vector<ClipId> let_go;
    auto r = engine.print_midi_fx(0);
    REQUIRE(r);
    CHECK_FALSE(r.waits);
    rig.run(512);
    CHECK(engine.track_clip(0).pending == r.printed);
    CHECK_FALSE(engine.track_midi_fx(0).slots[0].on);
    REQUIRE(engine.restore_clips(engine.capture_clips(), unprinted, let_go)); // the set's UNDO
    rig.run(512);
    CHECK(engine.track_clip(0).pending == clip);
    CHECK(engine.track_midi_fx(0).slots[0].on);
    CHECK(let_go == std::vector<ClipId>{r.printed});
    CHECK(engine.let_go_clip(r.printed) == Engine::ClipLetGo::gone);
    let_go.clear();

    // Playing: undone before the loop start, the print never lands.
    rig.to_bar();
    REQUIRE(engine.push_command(Command::make_transport(TransportAction::start)));
    rig.run(beat);
    REQUIRE(engine.track_clip(0).playing == clip);
    const pun::engine::ClipsPart playing = engine.capture_clips();
    r = engine.print_midi_fx(0);
    REQUIRE(r);
    CHECK(r.waits);
    rig.run(beat);
    REQUIRE(engine.restore_clips(engine.capture_clips(), playing, let_go));
    rig.run(3 * beat);
    CHECK(engine.track_clip(0).playing == clip);
    CHECK(engine.track_midi_fx(0).slots[0].on);

    // Refused: no clip, nothing printable.
    CHECK(engine.print_midi_fx(1).status == PrintFxStatus::no_such_clip);
    REQUIRE(engine.set_track_midi_fx_on(0, 0, false));
    CHECK(engine.print_midi_fx(0).status == PrintFxStatus::nothing);
}

TEST_CASE("print fx: the print with the effects OFF sounds as the clip through them", "[print-fx][engine][render]")
{
    for (const bool dotted : {false, true}) {
        INFO("dotted " << dotted);
        Rig rig;
        Engine& engine = rig.engine;
        REQUIRE(engine.set_track_midi_fx(0, 0, MidiFxType::arp));
        // Swing and Gate exact in frames, no step ringing past the loop's end
        // (a clip's notes end inside it: such a note would be cut there).
        REQUIRE(engine.set_track_midi_fx_param(0, 0, A::swing, dotted ? 0.5f : 0.625f));
        REQUIRE(engine.set_track_midi_fx_param(0, 0, A::gate, dotted ? 0.25f : 0.75f));
        if (dotted) {
            // 1/16 dotted, its steps elsewhere each pass: the print is 3
            // bars, its steps where they fall from the loop start it lands on.
            REQUIRE(engine.set_track_midi_fx_param(0, 0, A::feel, 2.0f));
        }
        const ClipId clip = engine.clip_store().create(chord_clip());
        rig.to_bar();
        REQUIRE(engine.push_command(Command::make_transport(TransportAction::start)));
        REQUIRE(engine.push_command(Command::make_play_clip(0, clip)));
        const std::int64_t span = (dotted ? 3 : 1) * bar; // the print's length
        rig.run(span); // every note heard once (the pitch copies made)
        std::vector<float> live;
        rig.run(span, &live); // the clip through the ARP
        const auto r = engine.print_midi_fx(0);
        REQUIRE(r);
        CHECK(static_cast<std::int64_t>(r.passes) * bar == span);
        // The print lands at the next loop start of the original: the end of
        // this span (dotted: the original's 1-bar loop, a whole number of times).
        std::vector<float> printed;
        rig.run(span, &printed);
        CHECK(engine.track_clip(0).playing == r.printed);
        CHECK_FALSE(engine.track_midi_fx(0).slots[0].on);
        REQUIRE(live.size() == printed.size());
        double peak = 0.0;
        double diff = 0.0;
        std::int64_t first = -1;
        for (std::size_t i = 0; i < live.size(); ++i) {
            peak = std::max(peak, static_cast<double>(std::abs(live[i])));
            diff = std::max(diff, static_cast<double>(std::abs(live[i] - printed[i])));
            if (first < 0 && std::abs(live[i] - printed[i]) > 1e-3f) {
                first = static_cast<std::int64_t>(i);
            }
        }
        CHECK(peak > 0.05);
        INFO("first " << first);
        CHECK(diff < 1e-3);
    }
}

TEST_CASE("print fx: a print landing, waiting and undone on the audio thread doesn't allocate or lock",
          "[print-fx][engine][realtime][rt-guard]")
{
    if constexpr (pun::engine::audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        EngineConfig config = manual_config();
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        engine.prepare(rate, 256);
        for (std::size_t t = 0; t < 4; ++t) {
            engine.publish(t, pun::test::sampler_snapshot(pun::test::dc_sample(0.1f, 480000), 60,
                                                         pun::test::instant_envelope()));
            REQUIRE(engine.set_track_midi_fx(t, 0, t % 2 == 0 ? MidiFxType::arp : MidiFxType::chord));
            REQUIRE(engine.set_track_midi_fx(t, 1, MidiFxType::offset));
        }
        const ClipId clip = engine.clip_store().create(chord_clip());
        SceneContents sc;
        sc.slots = {clip, clip, clip, clip};
        sc.beats = 4;
        const SceneId scene = engine.create_scene(sc);
        REQUIRE(engine.launch_scene(scene, pun::engine::LaunchQuantize::immediate));
        REQUIRE(engine.push_command(Command::make_transport(TransportAction::start)));
        render(engine, bar / 2);
        // The set's UNDO (its clips part) takes the prints back.
        const pun::engine::ClipsPart unprinted = engine.capture_clips();
        std::vector<ClipId> let_go;
        for (std::size_t t = 0; t < 4; ++t) {
            const pun::engine::ClipsPart before = engine.capture_clips();
            const auto r = engine.print_midi_fx(t);
            REQUIRE(r);
            render(engine, beat / 2);
            if (t == 3) {
                REQUIRE(engine.restore_clips(engine.capture_clips(), before, let_go)); // before it lands
            }
        }
        render(engine, 2 * bar); // the others land at the loop start
        REQUIRE(engine.restore_clips(engine.capture_clips(), unprinted, let_go)); // the rest
        render(engine, bar);
        for (const ClipId id : let_go) {
            CHECK(engine.let_go_clip(id) == Engine::ClipLetGo::gone);
        }
        render(engine, bar);
        CHECK(log.total() == 0);
    } else {
        SUCCEED("guard compiled out in release builds");
    }
}
