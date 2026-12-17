// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Hidden notes (issue #438): making a clip shorter keeps the notes past its
// new end hidden, and making it longer brings them back unchanged. A note
// crossing the new end plays cut there and comes back whole. x2, SHIFT,
// TRANS, clearing a row and CLEAR ALL each treat the hidden notes as the
// ADR says; the clip player never plays a hidden note.

#include "support/offline_render.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/clip.hpp>
#include <pun/engine/clip_edit.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/record.hpp>
#include <pun/engine/set_state.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <memory>
#include <vector>

using pun::engine::ClipContents;
using pun::engine::ClipEdit;
using pun::engine::ClipId;
using pun::engine::ClipNote;
using pun::engine::ClipTick;
using pun::engine::Command;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::Event;
using pun::engine::EventType;
using pun::engine::TransportAction;
using pun::engine::resized;
using pun::test::BlockSizes;
using pun::test::OfflineRenderOptions;
using pun::test::Script;

namespace {

constexpr ClipTick bar = pun::engine::ticks_per_bar; // 3840

ClipNote note(std::uint8_t pitch, ClipTick start, ClipTick length, std::uint8_t velocity = 100, bool accent = false)
{
    return ClipNote{pitch, start, length, velocity, accent};
}

// 4 bars: a note in each bar, one crossing from bar 2 into bar 3 (pitch 62),
// an accented one in bar 4.
ClipContents four_bars()
{
    ClipContents c;
    c.beats = 16;
    c.notes = {note(60, 0, 240),       note(60, bar, 480),          note(62, 2 * bar - 480, 960, 90),
               note(64, 2 * bar, 240), note(67, 3 * bar + 240, 240, 120, true)};
    c.rows = {72};
    return normalize(c);
}

EngineConfig manual_config()
{
    EngineConfig config = pun::test::manual_pitch_cache({}, 0);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    return config;
}

} // namespace

TEST_CASE("hidden notes: 4 bars to 2 and back to 4 gives the same notes", "[clip][hidden-notes]")
{
    const ClipContents whole = four_bars();
    const ClipContents two = resized(whole, 8);
    CHECK(two.beats == 8);
    // Only what is inside the 2 bars shows; the crossing note is cut at the end.
    CHECK(two.notes == std::vector<ClipNote>{note(60, 0, 240), note(60, bar, 480), note(62, 2 * bar - 480, 480, 90)});
    // Hidden whole: the crossing note and the two past the end.
    CHECK(two.hidden == std::vector<ClipNote>{note(62, 2 * bar - 480, 960, 90), note(64, 2 * bar, 240),
                                              note(67, 3 * bar + 240, 240, 120, true)});
    CHECK(normalize(two) == two); // a normalised state, kept as it is

    const ClipContents back = resized(two, 16);
    CHECK(back == whole);
    CHECK(back.hidden.empty());

    // Down to 1 bar and up again in steps: the same.
    CHECK(resized(resized(resized(whole, 4), 12), 16) == whole);
    // 3 bars hides only bar 4.
    const ClipContents three = resized(whole, 12);
    CHECK(three.hidden == std::vector<ClipNote>{note(67, 3 * bar + 240, 240, 120, true)});
    CHECK(resized(three, 16) == whole);
}

TEST_CASE("hidden notes: a note crossing the end plays cut and comes back whole, as edited", "[clip][hidden-notes]")
{
    const ClipContents two = resized(four_bars(), 8);
    // Its velocity changed while cut: it comes back whole with the new one.
    const ClipContents louder = pun::engine::set_step_velocity(two, 62, (2 * bar - 480) / 240, 30);
    CHECK(louder.hidden.size() == 3);
    const ClipContents back = resized(louder, 16);
    REQUIRE(back.notes.size() == 5);
    CHECK(back.notes[2] == note(62, 2 * bar - 480, 960, 30));

    // Its visible part removed (a tap): its hidden whole goes too.
    const ClipContents tapped = pun::engine::toggle_step(two, 62, (2 * bar - 480) / 240);
    CHECK(tapped.hidden.size() == 2);
    const ClipContents tapped_back = resized(tapped, 16);
    CHECK(tapped_back.notes.size() == 4); // 62 gone, the rest back
    for (const ClipNote& n : tapped_back.notes) {
        CHECK(n.pitch != 62);
    }

    // Made shorter inside the clip: it stays that length when the clip grows.
    const ClipContents shorter = pun::engine::set_step_length(two, 62, (2 * bar - 480) / 240, 1);
    const ClipContents shorter_back = resized(shorter, 16);
    REQUIRE(shorter_back.notes.size() == 5);
    CHECK(shorter_back.notes[2] == note(62, 2 * bar - 480, 240, 90));

    // A new note on its row inside the clip cuts it: no whole to come back.
    const ClipContents cut = pun::engine::toggle_step(two, 62, (2 * bar - 240) / 240);
    CHECK(cut.hidden.size() == 2);
}

TEST_CASE("hidden notes: setting the length by hand keeps none inside the clip", "[clip][hidden-notes]")
{
    ClipContents two = resized(four_bars(), 8);
    two.beats = 16; // not through resized(): the old rule
    const ClipContents c = normalize(two);
    CHECK(c.notes.size() == 3);
    CHECK(c.hidden.empty()); // every hidden note would be inside: dropped
    // Hidden notes past the clip's end stay through any normalize.
    ClipContents one = resized(four_bars(), 4);
    one.notes.push_back(note(65, 960, 240));
    CHECK(normalize(one).hidden == resized(four_bars(), 4).hidden);
}

TEST_CASE("hidden notes: x2 copies what shows and replaces the hidden notes in the new half", "[clip][hidden-notes]")
{
    ClipContents whole = four_bars();
    whole.notes.push_back(note(71, 5 * bar, 240)); // past bar 4 once the clip is 8 bars
    whole.beats = 24;
    whole = normalize(whole);
    const ClipContents one = resized(whole, 4);
    REQUIRE(one.hidden.size() == 5);

    const ClipContents doubled = pun::engine::double_length(one);
    CHECK(doubled.beats == 8);
    CHECK(doubled.notes == std::vector<ClipNote>{note(60, 0, 240), note(60, bar, 240)});
    // Bar 2's hidden notes are replaced by the copy; those past bar 2 stay.
    CHECK(doubled.hidden == std::vector<ClipNote>{note(64, 2 * bar, 240), note(67, 3 * bar + 240, 240, 120, true),
                                                  note(71, 5 * bar, 240)});
    // Bar 2's notes (60, and 62 into bar 3) went with the new half.
    const ClipContents grown = resized(doubled, 24);
    CHECK(grown.notes == std::vector<ClipNote>{note(60, 0, 240), note(60, bar, 240), note(64, 2 * bar, 240),
                                               note(67, 3 * bar + 240, 240, 120, true), note(71, 5 * bar, 240)});
}

TEST_CASE("hidden notes: SHIFT moves what shows, TRANS moves them too, CLEAR clears them", "[clip][hidden-notes]")
{
    const ClipContents two = resized(four_bars(), 8);

    // SHIFT: the hidden notes past the end stay where they are; the crossing
    // note moved loses its hidden whole.
    const ClipContents shifted = pun::engine::shift_steps(two, 1);
    CHECK(shifted.hidden == std::vector<ClipNote>{note(64, 2 * bar, 240), note(67, 3 * bar + 240, 240, 120, true)});
    const ClipContents shifted_back = resized(shifted, 16);
    // (62 split by SHIFT: its part past the end sounds from the start.)
    CHECK(shifted_back.notes == std::vector<ClipNote>{note(62, 0, 240, 90), note(60, 240, 240),
                                                      note(60, bar + 240, 480), note(62, 2 * bar - 240, 240, 90),
                                                      note(64, 2 * bar, 240), note(67, 3 * bar + 240, 240, 120, true)});

    // TRANS: every note, hidden ones too, so they come back in key.
    const ClipContents up = pun::engine::transposed(two, 2);
    CHECK(up.hidden == std::vector<ClipNote>{note(64, 2 * bar - 480, 960, 90), note(66, 2 * bar, 240),
                                             note(69, 3 * bar + 240, 240, 120, true)});
    CHECK(resized(up, 16) == pun::engine::transposed(four_bars(), 2));

    // Clearing a row clears its hidden notes; CLEAR ALL clears them all.
    const ClipContents no_64 = pun::engine::clear_row(two, 64);
    CHECK(no_64.hidden.size() == 2);
    const ClipContents cleared = pun::engine::apply_edit(two, ClipEdit::clear());
    CHECK(cleared.notes.empty());
    CHECK(cleared.hidden.empty());
    CHECK(resized(cleared, 16).notes.empty());
}

TEST_CASE("hidden notes: a REC pass over the clip keeps the hidden notes past its end", "[clip][hidden-notes]")
{
    // REPL clears what it passes over; the hidden notes are past the end.
    const ClipContents two = resized(four_bars(), 8);
    const ClipContents replaced = pun::engine::clear_passed(two, 0, 2 * bar);
    CHECK(replaced.notes.empty());
    CHECK(replaced.hidden == std::vector<ClipNote>{note(64, 2 * bar, 240), note(67, 3 * bar + 240, 240, 120, true)});
}

TEST_CASE("hidden notes: the engine keeps them through edits, undo and a set's state", "[clip][hidden-notes]")
{
    Engine engine(manual_config());
    engine.prepare(48000.0, 512);
    const ClipId id = engine.clip_store().create(four_bars());
    const auto clip = [&] { return engine.clip_store().get(id); };
    REQUIRE(engine.edit_clip_contents(id, resized(clip()->contents(), 8)));
    CHECK(clip()->notes().size() == 3);
    CHECK(clip()->contents().hidden.size() == 3);
    // A step edit keeps them.
    REQUIRE(engine.edit_clip(id, ClipEdit::toggle(72, 3)));
    CHECK(clip()->contents().hidden.size() == 3);
    // The set's state holds them; loading it back gives the same clip.
    const pun::engine::SetState state = engine.capture_set();
    bool found = false;
    for (const auto& c : state.clips) {
        if (c.id == id) {
            found = true;
            CHECK(c.contents == clip()->contents());
        }
    }
    CHECK(found);
    REQUIRE(engine.edit_clip_contents(id, resized(clip()->contents(), 16)));
    ClipContents want = pun::engine::toggle_step(four_bars(), 72, 3);
    want.name = clip()->name(); // the store's
    CHECK(clip()->contents() == want);
}

TEST_CASE("hidden notes: the clip player never plays one", "[clip][hidden-notes][engine]")
{
    Engine engine(manual_config());
    engine.prepare(48000.0, 512);
    engine.publish(0, pun::test::sampler_snapshot(pun::test::dc_sample(0.25f, 480000), 60,
                                                  pun::test::instant_envelope()));
    const ClipId id = engine.clip_store().create(resized(four_bars(), 8)); // 2 bars, 192000 frames at 120
    std::vector<Event> events;
    OfflineRenderOptions options;
    options.channels = 1;
    options.blocks = BlockSizes::random(1, 400, 7);
    options.events = &events;
    options.script = {{0, Command::make_transport(TransportAction::start)}, {0, Command::make_play_clip(0, id)}};
    (void)pun::test::render_offline(engine, 3 * 192000 + 1000, options);
    REQUIRE(engine.dropped_events() == 0);

    int ons_60 = 0;
    std::vector<std::int64_t> on_62;
    std::vector<std::int64_t> off_62;
    for (const Event& e : events) {
        if (e.type != EventType::clip_note) {
            continue;
        }
        const auto& n = e.payload.clip_note;
        CHECK(n.pitch != 64); // hidden
        CHECK(n.pitch != 67); // hidden
        if (n.pitch == 60 && n.on) {
            ++ons_60;
        }
        if (n.pitch == 62) {
            (n.on ? on_62 : off_62).push_back(e.sample_time);
        }
    }
    CHECK(ons_60 == 7); // 2 a loop, 3 loops, and the 4th loop's first
    // The crossing note plays cut at the clip's end: 480 ticks (12000 frames).
    REQUIRE(on_62.size() == 3);
    REQUIRE(off_62.size() == 3);
    for (std::size_t i = 0; i < 3; ++i) {
        const auto loop = static_cast<std::int64_t>(i) * 192000;
        CHECK(on_62[i] == loop + 180000);
        CHECK(off_62[i] == loop + 192000);
    }
}
