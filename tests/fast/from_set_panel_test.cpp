// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The FROM SET panel's plain part (issue #450, ADR 0474): its layout in
// SHAPE's place at row 220, row 400 and 1280 x 800 (inside the block, no
// overlaps, no button narrower than tall, "+N" where clips don't fit), what a
// pick lights and the copy each key makes, the notes, the menu entry and its
// shortcut, and the app actions.

#include <pun/ui/frame_layout.hpp>
#include <pun/ui/from_set.hpp>
#include <pun/ui/from_set_panel.hpp>
#include <pun/ui/mapping_list.hpp>
#include <pun/ui/set_session.hpp>
#include <pun/ui/shortcut.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <optional>
#include <string>
#include <vector>

namespace e = pun::engine;
namespace u = pun::ui;

namespace {

u::Rect sound_block(int width, int height, u::BottomHeight bottom)
{
    u::FrameOptions o;
    o.width = width;
    o.height = height;
    o.bottom = bottom;
    return u::layout_frame(o).sound;
}

bool overlap(const u::Rect& a, const u::Rect& b)
{
    return !a.empty() && !b.empty() && a.x < b.right() && b.x < a.right() && a.y < b.bottom() && b.y < a.bottom();
}

bool inside(const u::Rect& r, int w, int h)
{
    return r.x >= 0 && r.y >= 0 && r.right() <= w && r.bottom() <= h;
}

u::FromSetOutline outline()
{
    u::FromSetOutline o;
    o.name = "DRUMS";
    o.tempo_bpm = 124.0;
    u::FromSetTrack kick;
    kick.track = 0;
    kick.number = 1;
    kick.name = "KICK";
    kick.sounds[0] = {u::FromSetSoundKind::sample, "SAMPLE 0.6 S"};
    kick.track_fx = {"DIST", "EQ"};
    for (int i = 0; i < 5; ++i) {
        u::FromSetClip c;
        c.id = static_cast<e::ClipId>(10 + i);
        c.name = "C" + std::to_string(i);
        c.bars = 4;
        kick.clips.push_back(c);
    }
    u::FromSetTrack bass;
    bass.track = 3;
    bass.number = 2;
    bass.name = "BASS";
    bass.sounds[0] = {u::FromSetSoundKind::osc, "SAW"};
    bass.midi_fx = {"GLIDE"};
    o.tracks = {kick, bass};
    return o;
}

} // namespace

TEST_CASE("from set panel: the layout at row 220, row 400 and 1280 x 800", "[ui][from_set]")
{
    struct Size {
        int w, h;
        u::BottomHeight bottom;
        std::size_t rows_at_least;
    };
    for (const auto& s : {Size{1920, 1080, u::BottomHeight::normal, 7}, Size{1920, 1080, u::BottomHeight::grown, 6},
                          Size{1280, 800, u::BottomHeight::normal, 4}}) {
        const auto block = sound_block(s.w, s.h, s.bottom);
        INFO(s.w << "x" << s.h << " row " << static_cast<int>(s.bottom) << ": SOUND " << block.w << "x" << block.h);
        REQUIRE_FALSE(block.empty());
        const auto l = u::layout_from_set_panel(block.w, block.h);
        CHECK(l.rows_shown >= s.rows_at_least);

        // Every button: inside the block, square or wide, 44 px at least.
        std::vector<u::Rect> buttons{l.stop, l.other_set, l.close, l.up, l.down, l.into};
        for (const auto& k : l.keys) {
            buttons.push_back(k);
        }
        for (const auto& b : buttons) {
            CHECK(inside(b, block.w, block.h));
            CHECK(b.h >= 44);
            CHECK(b.w >= b.h);
        }
        CHECK(l.file.w >= l.file.h);
        CHECK(l.confirm_no.w >= 44);
        CHECK(l.confirm_yes.w >= 44);
        CHECK_FALSE(overlap(l.confirm_no, l.confirm_yes));
        for (std::size_t i = 0; i < buttons.size(); ++i) {
            for (std::size_t j = i + 1; j < buttons.size(); ++j) {
                CHECK_FALSE(overlap(buttons[i], buttons[j]));
            }
        }
        CHECK_FALSE(overlap(l.title, l.name));
        CHECK_FALSE(overlap(l.name, l.stop));

        // The grid: the rows' cells and clip tiles inside, between the heads
        // and the line over the keys, apart from each other and the keys.
        std::vector<u::Rect> cells;
        for (std::size_t r = 0; r < l.rows_shown; ++r) {
            for (std::size_t c = 0; c + 1 < u::from_set_column_count; ++c) {
                cells.push_back(u::from_set_cell(l, r, static_cast<u::FromSetColumn>(c)));
            }
            const auto tiles = u::from_set_clip_tiles(l, r, 9, 0);
            cells.insert(cells.end(), tiles.tiles.begin(), tiles.tiles.end());
            cells.push_back(tiles.more);
            CHECK(tiles.hidden > 0); // nine clips never fit
            CHECK(tiles.more.w >= tiles.more.h); // "+N": square
        }
        for (std::size_t i = 0; i < cells.size(); ++i) {
            CHECK(inside(cells[i], block.w, block.h));
            CHECK(cells[i].y >= l.heads[0].bottom());
            CHECK(cells[i].bottom() <= l.note.y);
            for (std::size_t j = i + 1; j < cells.size(); ++j) {
                CHECK_FALSE(overlap(cells[i], cells[j]));
            }
        }
        CHECK_FALSE(overlap(l.note, l.range));
        CHECK(l.note.bottom() <= l.keys[0].y);
        CHECK(l.clips_fit >= 2);
        // The list of recent sets: rows inside, under its head.
        CHECK(inside(u::from_set_list_row(l, 0), block.w, block.h));
        CHECK(u::from_set_list_row(l, 0).y >= l.list_head.bottom());
    }
    // 1280 x 800: three clips don't fit, two do beside "+1"; at row 220
    // (1920) all three fit.
    {
        const auto b = sound_block(1280, 800, u::BottomHeight::normal);
        const auto l = u::layout_from_set_panel(b.w, b.h);
        const auto t = u::from_set_clip_tiles(l, 0, 3, 0);
        CHECK(t.count == 2);
        CHECK(t.hidden == 1);
        CHECK(u::from_set_next_clip_offset(l, 3, 0) == 2);
        CHECK(u::from_set_next_clip_offset(l, 3, 2) == 0);
        CHECK(u::from_set_clip_tiles(l, 0, 3, 2).count == 1);
        CHECK(u::from_set_offset_showing(l, 3, 0, 2) == 2);
        CHECK(u::from_set_offset_showing(l, 3, 2, 2) == 2);
        const auto wide = sound_block(1920, 1080, u::BottomHeight::normal);
        const auto lw = u::layout_from_set_panel(wide.w, wide.h);
        CHECK(u::from_set_clip_tiles(lw, 0, 3, 0).hidden == 0);
        CHECK(lw.row_h == u::from_set_panel::row_tall);
        CHECK(l.row_h == u::from_set_panel::row_short);
    }
    CHECK(u::from_set_first_showing(0, 4, 7, 5) == 2);
    CHECK(u::from_set_first_showing(2, 4, 7, 3) == 2);
    CHECK(u::from_set_first_showing(2, 4, 7, 0) == 0);
    CHECK(u::from_set_first_showing(5, 4, 3, 2) == 0);
    CHECK(u::from_set_range_text(0, 4, 7) == "1-4 OF 7");
    CHECK(u::from_set_range_text(4, 4, 7) == "5-7 OF 7");
}

TEST_CASE("from set panel: a pick lights the key that copies it, each key's copy", "[ui][from_set]")
{
    const auto o = outline();
    u::FromSetInto into;
    into.selected = 1;
    into.selected_number = "02";
    into.selected_name = "BASS_LOOP";
    into.on_row = true;
    into.empty = false;
    into.free = 7;
    into.free_number = "08";

    // Nothing picked: nothing lit, no copy.
    for (std::size_t k = 0; k + 1 < u::from_set_key_count; ++k) {
        const auto key = static_cast<u::FromSetKey>(k);
        CHECK_FALSE(u::from_set_request(key, o, {}, into));
        CHECK_FALSE(u::from_set_key_look(key, o, {}, into, false).lit);
    }
    CHECK_FALSE(u::from_set_key_look(u::FromSetKey::undo, o, {}, into, false).enabled);
    CHECK(u::from_set_key_look(u::FromSetKey::undo, o, {}, into, true).enabled);

    using I = u::FromSetItem;
    using K = u::FromSetKey;
    CHECK(u::from_set_lit_key({I::track, 0, 0}) == K::track);
    CHECK(u::from_set_lit_key({I::sound_a, 0, 0}) == K::sound);
    CHECK(u::from_set_lit_key({I::sound_b, 0, 0}) == K::sound);
    CHECK(u::from_set_lit_key({I::track_fx, 0, 0}) == K::track_fx);
    CHECK(u::from_set_lit_key({I::midi_fx, 0, 0}) == K::midi_fx);
    CHECK(u::from_set_lit_key({I::clip, 0, 2}) == K::clip);

    // A clip of KICK picked: CLIP lit, its copy names the other set's clip.
    const u::FromSetPick clip{I::clip, 0, 2};
    CHECK(u::from_set_key_look(K::clip, o, clip, into, false).lit);
    CHECK(u::from_set_key_look(K::clip, o, clip, into, false).detail == "> 02");
    CHECK_FALSE(u::from_set_key_look(K::sound, o, clip, into, false).lit);
    const auto rc = u::from_set_request(K::clip, o, clip, into);
    REQUIRE(rc);
    CHECK(rc->part == u::FromSetPart::clip);
    CHECK(rc->source_track == 0);
    CHECK(rc->clip == 12);
    CHECK_FALSE(rc->into);
    const auto all = u::from_set_request(K::all_clips, o, clip, into);
    REQUIRE(all);
    CHECK(all->part == u::FromSetPart::clips);
    // KICK has no MIDI FX: that key can't act; its TRACK FX can.
    CHECK_FALSE(u::from_set_request(K::midi_fx, o, clip, into));
    CHECK_FALSE(u::from_set_key_look(K::midi_fx, o, clip, into, false).enabled);
    CHECK(u::from_set_request(K::track_fx, o, clip, into)->part == u::FromSetPart::track_fx);
    CHECK(u::from_set_request(K::sound, o, clip, into)->part == u::FromSetPart::sound);

    // TRACK: the selected track used, so the first free one, named on the
    // key; TRACK OVER is the confirmed copy over the selected one.
    const u::FromSetPick bass{I::track, 1, 0};
    const auto look = u::from_set_key_look(K::track, o, bass, into, false);
    CHECK(look.text == "COPY TRACK");
    CHECK(look.detail == "> NEW 08");
    CHECK(look.lit);
    const auto rt = u::from_set_request(K::track, o, bass, into);
    REQUIRE(rt);
    CHECK(rt->part == u::FromSetPart::track);
    CHECK(rt->source_track == 3);
    CHECK_FALSE(rt->into);
    CHECK_FALSE(rt->confirm);
    CHECK(u::from_set_key_look(K::track_over, o, bass, into, false).detail == "OVER 02");
    const auto over = u::from_set_request(K::track_over, o, bass, into);
    REQUIRE(over);
    CHECK(over->into == std::optional<std::size_t>(1));
    CHECK(over->confirm);
    CHECK(u::from_set_confirm_note(o, bass, into) ==
          "REPLACE T02 BASS_LOOP WITH T02 BASS? \xe2\x9c\x93 TO REPLACE, UNDO BRINGS IT BACK");
    // The selected track empty: TRACK goes there, TRACK OVER has nothing to do.
    auto empty = into;
    empty.empty = true;
    CHECK(u::from_set_key_look(K::track, o, bass, empty, false).detail == "> 02");
    CHECK_FALSE(u::from_set_request(K::track_over, o, bass, empty));
    // Every track in use and the selected one used: TRACK can't act.
    auto full = into;
    full.free.reset();
    CHECK_FALSE(u::from_set_request(K::track, o, bass, full));
    CHECK(u::from_set_key_look(K::track, o, bass, full, false).detail == "ALL IN USE");

    // What can be heard, the notes.
    CHECK(u::from_set_pick_plays(o, {I::sound_a, 0, 0}));
    CHECK_FALSE(u::from_set_pick_plays(o, {I::sound_b, 0, 0})); // no B
    CHECK_FALSE(u::from_set_pick_plays(o, {I::track_fx, 0, 0}));
    CHECK(u::from_set_pick_plays(o, clip));
    CHECK(u::from_set_valid_pick(o, {I::clip, 0, 9}) == u::FromSetPick{});
    CHECK(u::from_set_valid_pick(o, {I::track, 5, 0}) == u::FromSetPick{});
    CHECK(u::from_set_picked_note(o, clip) == "PICKED T01 KICK · C2 4 BARS. THE LIT KEY COPIES IT");
    CHECK(u::from_set_summary(o) == "2 TRACKS · 5 CLIPS · 124 BPM 4/4");
    CHECK(u::from_set_chain_names(o.tracks[0].track_fx) == "DIST · EQ");
    CHECK(u::from_set_chain_count(1) == "1 EFFECT");
    CHECK(u::from_set_bars_text(1) == "1 BAR");
}

TEST_CASE("from set panel: FROM SET... in the menu and Ctrl+Shift+O, the app actions", "[ui][from_set]")
{
    const pun::ui::ScopedKeyPlatform keys(pun::ui::KeyPlatform::other);
    const auto entries = u::set_menu_entries({});
    CHECK(entries[static_cast<std::size_t>(u::SetCommand::from_set)].label == "FROM SET...");
    CHECK(entries[static_cast<std::size_t>(u::SetCommand::from_set)].shortcut == "CTRL+SHIFT+O");
    CHECK(u::set_shortcut('O', true, true, false) == u::SetCommand::from_set);
    CHECK(u::set_shortcut('O', true, false, false) == u::SetCommand::open);

    for (std::size_t i = 0; i < u::from_set_ctl_count; ++i) {
        const auto c = static_cast<u::FromSetCtl>(i);
        const auto name = u::from_set_action_name(c);
        CHECK(name.starts_with("fromset_"));
        CHECK(u::parse_from_set_action(name) == c);
        CHECK(u::app_action_words(name).known);
    }
    CHECK(u::app_action_words("fromset_copy_track_fx").text == "FROM SET COPY TRACK FX");
    CHECK(u::app_action_words("fromset_open").text == "FROM SET OPEN");
    CHECK_FALSE(u::parse_from_set_action("fromset_nothing"));
    for (std::size_t k = 0; k < u::from_set_key_count; ++k) {
        const auto key = static_cast<u::FromSetKey>(k);
        CHECK(u::from_set_ctl_key(u::from_set_key_ctl(key)) == key);
    }

    // A learn tap finds each control where it is drawn.
    const auto b = sound_block(1920, 1080, u::BottomHeight::normal);
    const auto l = u::layout_from_set_panel(b.w, b.h);
    for (std::size_t i = 0; i < u::from_set_ctl_count; ++i) {
        const auto c = static_cast<u::FromSetCtl>(i);
        if (c == u::FromSetCtl::confirm || c == u::FromSetCtl::cancel || c == u::FromSetCtl::file) {
            continue; // in TRACK OVER's place while it asks; FILE... on the list
        }
        const auto r = u::from_set_ctl_rect(l, true, c);
        INFO(u::from_set_action_name(c));
        REQUIRE_FALSE(r.empty());
        CHECK(u::from_set_ctl_at(l, true, r.x + r.w / 2, r.y + r.h / 2) == c);
    }
    const auto third_row_fx = u::from_set_cell(l, 2, u::FromSetColumn::track_fx);
    CHECK(u::from_set_ctl_at(l, true, third_row_fx.x + 4, third_row_fx.y + 4) == u::FromSetCtl::pick_track_fx);
    CHECK(u::from_set_ctl_at(l, false, l.file.x + 4, l.file.y + 4) == u::FromSetCtl::file);
}

TEST_CASE("from set panel: the demo set holds seven tracks of every kind", "[ui][from_set]")
{
    const auto s = u::demo_from_set_state();
    REQUIRE(s.row.tracks.size() == 7);
    CHECK(s.row.tracks[3].name == "BASS");
    CHECK(s.clips.size() == 18);
    std::vector<std::array<u::FromSetAudio, 2>> audio(s.tracks.size());
    const auto o = u::from_set_outline("drums", s, audio);
    REQUIRE(o.tracks.size() == 7);
    CHECK(o.tracks[3].clips.size() == 3);
    CHECK(o.tracks[3].clips[1].name == "CHORUS");
    CHECK(o.tracks[3].sounds[0].kind == u::FromSetSoundKind::osc);
    CHECK(o.tracks[4].sounds[0].kind == u::FromSetSoundKind::speech);
    CHECK(o.tracks[6].clips.size() == 5);
}
