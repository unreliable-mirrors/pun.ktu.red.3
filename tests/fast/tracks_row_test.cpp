// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The TRACKS row's logic (issue #80; ADR 0052, 0074, 0021): the track list
// (+ ADD, delete, move, names, colours), the cell layout across widths,
// scrolling by whole cells and the pinned tab, the position bar, what each
// cell shows per state, MUTE MODE, the row's MIDI learn actions, typing a
// name and the edit strip's layout.

#include "support/test_samples.hpp"

#include <pun/engine/engine.hpp>
#include <pun/ui/controls.hpp>
#include <pun/ui/frame_layout.hpp>
#include <pun/ui/tracks_row.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cmath>
#include <string>
#include <utility>
#include <vector>

using pun::engine::TrackSource;
using pun::ui::CellContext;
using pun::ui::CellFrame;
using pun::ui::CellGlyph;
using pun::ui::PinSide;
using pun::ui::RowAction;
using pun::ui::RowActionKind;
using pun::ui::RowScroll;
using pun::ui::TrackList;
using pun::ui::TrackView;
namespace tracks = pun::ui::tracks;

namespace {

float db(float d)
{
    return std::pow(10.0f, d / 20.0f);
}

} // namespace

TEST_CASE("tracks row: + ADD enables the next engine track in the next free colour; delete and move", "[ui][tracks]")
{
    TrackList list(16, 1);
    REQUIRE(list.count() == 1);
    REQUIRE(list.engine_track(0) == 0);
    REQUIRE(list.name(0) == "TRACK 01");
    REQUIRE(list.colour_at(0) == 0); // CYAN

    // + ADD: engine track 1, ORANGE; then 2, AZURE.
    REQUIRE(list.add() == 1u);
    REQUIRE(list.add() == 2u);
    REQUIRE(list.engine_track(2) == 2);
    REQUIRE(list.colour_at(1) == 1);
    REQUIRE(list.colour_at(2) == 2);

    // Delete 02: the row closes up; the next + ADD takes the free engine
    // track 1 again, in the free colour (ORANGE), at the end.
    REQUIRE(list.remove(1));
    REQUIRE(list.count() == 2);
    REQUIRE(list.engine_track(1) == 2);
    REQUIRE(list.name(1) == "TRACK 02"); // the default name follows the position
    REQUIRE(list.add() == 2u);
    REQUIRE(list.engine_track(2) == 1);
    REQUIRE(list.colour_at(2) == 1);

    // MOVE ◀ ▶ swaps with the neighbour; not past the ends.
    REQUIRE(list.move(2, -1) == 1u);
    REQUIRE(list.engine_track(1) == 1);
    REQUIRE(list.engine_track(2) == 2);
    REQUIRE_FALSE(list.move(0, -1));
    REQUIRE_FALSE(list.move(2, 1));

    // Names: a rename sticks to the engine track; empty goes back.
    list.rename(2, "BASS_LOOP");
    REQUIRE(list.name(2) == "BASS_LOOP");
    REQUIRE(list.position_of(2) == 2u);
    REQUIRE(list.move(2, -1) == 1u);
    REQUIRE(list.name(1) == "BASS_LOOP");
    list.rename(2, "");
    REQUIRE(list.name(1) == "TRACK 02");

    // Colours wrap at 8; all 16 tracks fit, then the row is full.
    list.set_colour(2, 11);
    REQUIRE(list.colour(2) == 3);
    while (list.add()) {
    }
    REQUIRE(list.count() == 16);
    REQUIRE(list.full());
    REQUIRE_FALSE(list.add());
    // With all 8 colours in use they repeat in turn.
    REQUIRE(list.colour_at(15) < tracks::colours);

    // A track selected elsewhere joins the row once.
    TrackList small(16, 2);
    REQUIRE(small.enable(9) == 2u);
    REQUIRE(small.enable(9) == 2u);
    REQUIRE(small.count() == 3);
    REQUIRE_FALSE(small.enable(16));

    REQUIRE(pun::ui::cut_name("AMEN_BREAK_170") == "AMEN_BREAK...");
    REQUIRE(pun::ui::cut_name("BASS_LOOP") == "BASS_LOOP");
}

TEST_CASE("tracks row: whole 152 x 80 cells beside the fixed + ADD column, at any width", "[ui][tracks]")
{
    // The column (0105): 960 at 1280, 1024 at 1366, 1440 at 1920, 1920 at
    // 2560, 2580 at 3440, 3840 at 5120; 1920 with the visuals off.
    struct Case {
        int width;
        int visible;
    };
    for (const auto c : {Case{960, 4}, Case{1024, 5}, Case{1440, 7}, Case{1920, 10}, Case{2580, 15}, Case{3840, 23}}) {
        CAPTURE(c.width);
        const auto l = pun::ui::layout_tracks_row(c.width);
        REQUIRE(l.visible == c.visible);
        REQUIRE(l.cells.w == c.visible * tracks::pitch - tracks::gap);
        // Everything inside the row, no overlap, + ADD at the right edge: the
        // whole fixed column, MUTE MODE's and SOLO MODE's room too (ADR 0332).
        REQUIRE(l.cells.right() <= l.add.x - tracks::gap);
        REQUIRE(l.add.right() == c.width);
        REQUIRE(l.add.w == tracks::fixed_w);
        REQUIRE(l.add.h == tracks::cell_h);
        REQUIRE(l.position_bar.y == tracks::cell_h);
        REQUIRE(l.position_bar.bottom() == pun::ui::frame::tracks_row_height);
        for (int slot = 0; slot < l.visible; ++slot) {
            const auto r = pun::ui::cell_rect(l, slot);
            REQUIRE(r.w == 152);
            REQUIRE(r.h == 80);
            REQUIRE(r.x == slot * 158);
            REQUIRE(r.right() <= l.cells.right());
        }
    }
    // The layout's own row: the frame's TRACKS row at 1280 is 960 x 88.
    pun::ui::FrameOptions o;
    o.width = 1280;
    o.height = 800;
    const auto frame = pun::ui::layout_frame(o);
    REQUIRE(frame.tracks_row.w == 960);
    REQUIRE(frame.tracks_row.h == tracks::cell_h + tracks::bar_h);
}

TEST_CASE("tracks row: scrolling by whole cells, bringing a track into view, the pinned tab", "[ui][tracks]")
{
    RowScroll s;
    const std::size_t count = 14;
    const int visible = 4;
    REQUIRE_FALSE(s.scroll(-1, count, visible));
    REQUIRE(s.scroll(3, count, visible));
    REQUIRE(s.offset() == 3);
    REQUIRE(s.scroll(100, count, visible));
    REQUIRE(s.offset() == 10); // the last 4 cells, never past the end

    // The fewest cells, landing at the near edge.
    REQUIRE(s.bring_into_view(2, count, visible));
    REQUIRE(s.offset() == 2);
    REQUIRE_FALSE(s.bring_into_view(4, count, visible)); // on screen already
    REQUIRE(s.bring_into_view(9, count, visible));
    REQUIRE(s.offset() == 6);

    // The selected track off screen pins a tab to the edge it went off.
    REQUIRE(s.pin(7, count, visible) == PinSide::none);
    REQUIRE(s.pin(1, count, visible) == PinSide::left);
    REQUIRE(s.pin(12, count, visible) == PinSide::right);

    // Fewer tracks than cells: no scrolling.
    RowScroll few;
    REQUIRE_FALSE(few.scroll(2, 3, visible));
    few.set_offset(5, 3, visible);
    REQUIRE(few.offset() == 0);

    // The position bar: a segment per track, the visible ones solid, the
    // selected one twice as tall; a tap position finds its track.
    const auto l = pun::ui::layout_tracks_row(960);
    const auto segs = pun::ui::position_bar(l, count, s, 1);
    REQUIRE(segs.size() == count);
    REQUIRE(segs.front().r.x == l.position_bar.x);
    REQUIRE(segs.back().r.right() <= l.position_bar.right());
    for (std::size_t i = 0; i < count; ++i) {
        CAPTURE(i);
        REQUIRE(segs[i].on_screen == (i >= 6 && i < 10));
        REQUIRE(segs[i].r.h == (i == 1 ? tracks::bar_h : tracks::bar_h / 2));
        if (i > 0) {
            REQUIRE(segs[i].r.x > segs[i - 1].r.right() - 1);
        }
        const int mid = segs[i].r.x + segs[i].r.w / 2;
        REQUIRE(pun::ui::position_at(l, count, mid) == i);
    }
    REQUIRE_FALSE(pun::ui::position_at(l, count, l.position_bar.right() + 5));
    // With no scrolling, every segment is solid.
    for (const auto& seg : pun::ui::position_bar(l, 3, few, 0)) {
        REQUIRE(seg.on_screen);
    }
}

TEST_CASE("tracks row: each cell state reads by shape, from the track's engine state", "[ui][tracks]")
{
    CellContext ctx;
    ctx.input_channels = 2;

    // Empty: dashed, NO SOURCE, no meter.
    TrackView t;
    auto l = pun::ui::cell_look(t, ctx);
    REQUIRE(l.frame == CellFrame::dashed);
    REQUIRE(l.state == "NO SOURCE");
    REQUIRE_FALSE(l.meter);
    REQUIRE(l.source_tag.empty());
    REQUIRE_FALSE(l.selected);

    // Listening: still dashed; the meter is the source's.
    t.source = TrackSource::stereo(0);
    t.source_peak = {db(-10.0f), db(-11.0f)};
    t.out_peak = {0.0f, 0.0f};
    l = pun::ui::cell_look(t, ctx);
    REQUIRE(l.frame == CellFrame::dashed);
    REQUIRE(l.state == "LISTENING");
    REQUIRE(l.meter);
    REQUIRE(l.meter_source);
    REQUIRE(l.meter_lit == 5); // -48 -36 -24 -18 -12
    REQUIRE(l.source_tag == "IN 1-2");

    // STOP ARMED: the frame and stripe blink on the beat; ARMED and the
    // squares are steady.
    t.take_armed = true;
    t.take_beats_left = 3;
    ctx.blink_on = true;
    l = pun::ui::cell_look(t, ctx);
    REQUIRE(l.state == "ARMED");
    REQUIRE(l.frame_px == 4);
    REQUIRE(l.stripe);
    REQUIRE(l.beats == 4);
    REQUIRE(l.beats_lit == 3);
    ctx.blink_on = false;
    const auto off = pun::ui::cell_look(t, ctx);
    REQUIRE(off.frame_px == 1);
    REQUIRE_FALSE(off.stripe);
    REQUIRE(off.state == l.state);
    REQUIRE(off.beats_lit == l.beats_lit);

    // A take kept: solid, idle with the root; the meter is the output.
    t.take_armed = false;
    t.has_sound = true;
    t.root_note = 66;
    l = pun::ui::cell_look(t, ctx);
    REQUIRE(l.frame == CellFrame::solid);
    REQUIRE(l.state == "IDLE F#3"); // C3 = 60 (#94)
    REQUIRE_FALSE(l.meter_source);
    REQUIRE(l.meter_lit == 0);
    // An unknown root after a speed change: C3 plays the original (ADR 0150).
    t.root_origin = pun::engine::RootOrigin::unknown;
    t.root_note = 67;
    REQUIRE(pun::ui::cell_look(t, ctx).state == "IDLE C3");
    t.root_origin = pun::engine::RootOrigin::given;
    t.root_note = 66;
    t.key_analyzing = true;
    REQUIRE(pun::ui::cell_look(t, ctx).state == "ANALYZING");
    t.key_analyzing = false;

    // Playing a clip: ▶, the clip and its step.
    t.clip_playing = true;
    t.clip = 12;
    t.step = 4;
    t.steps = 16;
    t.out_peak = {db(1.0f), db(-3.0f)}; // over 0 dB: the red segment
    l = pun::ui::cell_look(t, ctx);
    REQUIRE(l.glyph == CellGlyph::play);
    REQUIRE(l.state == "CLIP_012 05/16");
    REQUIRE(l.meter_lit == tracks::meter_segments);
    REQUIRE(l.meter_over);
    // Issue #150: the next step's line, made ahead; the last step wraps to 01.
    REQUIRE(l.state_next == "CLIP_012 06/16");
    t.step = 15;
    REQUIRE(pun::ui::cell_look(t, ctx).state == "CLIP_012 16/16");
    REQUIRE(pun::ui::cell_look(t, ctx).state_next == "CLIP_012 01/16");
    t.step = 4;

    // A launch pending, a stop pending.
    t.launch_pending = true;
    t.pending_clip = 31;
    l = pun::ui::cell_look(t, ctx);
    REQUIRE(l.glyph == CellGlyph::wait);
    REQUIRE(l.state == "CLIP_031");
    REQUIRE(l.state_next.empty()); // nothing counts: nothing to make ahead
    t.stop_pending = true;
    REQUIRE(pun::ui::cell_look(t, ctx).glyph == CellGlyph::stop);
    t.launch_pending = false;
    t.stop_pending = false;

    // Muted: the M block, a hollow meter; the clip line stays.
    t.mute = true;
    l = pun::ui::cell_look(t, ctx);
    REQUIRE(l.muted);
    REQUIRE(l.meter_hollow);
    REQUIRE(l.glyph == CellGlyph::play);
    t.clip_playing = false;
    REQUIRE(pun::ui::cell_look(t, ctx).state == "MUTED");
    t.mute = false;

    // Recording a MIDI clip: double 4 px frame, ●, steady (not red).
    t.recording = true;
    t.clip_playing = true;
    l = pun::ui::cell_look(t, ctx);
    REQUIRE(l.frame == CellFrame::doubled);
    REQUIRE(l.frame_px == 4);
    REQUIRE(l.glyph == CellGlyph::rec);
    REQUIRE(l.state == "REC 05/16");
    REQUIRE(l.state_next == "REC 06/16");
    REQUIRE_FALSE(l.state_alarm);
    t.recording = false;
    t.rec_armed = true;
    t.rec_beats_left = 2;
    l = pun::ui::cell_look(t, ctx);
    REQUIRE(l.frame == CellFrame::doubled);
    REQUIRE(l.state == "ARMED");
    REQUIRE(l.beats_lit == 2);
    t.rec_armed = false;
    t.clip_playing = false;

    // Source lost: dotted, NO SIGNAL in lavender (not red), no meter, ∅.
    TrackView lost;
    lost.source = TrackSource::stereo(2); // IN 3-4 on a 2-input device
    l = pun::ui::cell_look(lost, ctx);
    REQUIRE(l.frame == CellFrame::dotted);
    REQUIRE(l.state == "NO SIGNAL");
    REQUIRE(l.state_lavender);
    REQUIRE_FALSE(l.state_alarm);
    REQUIRE_FALSE(l.meter);
    REQUIRE(l.source_lost);
    REQUIRE(l.source_tag == "IN 3-4");
    ctx.input_channels = 4;
    REQUIRE(pun::ui::cell_look(lost, ctx).state == "LISTENING");
    ctx.input_channels = -1; // no device known: not lost
    REQUIRE_FALSE(pun::ui::cell_look(lost, ctx).source_lost);

    // An error: red frame, the red inverted state line.
    TrackView err;
    err.take_lost = true;
    l = pun::ui::cell_look(err, ctx);
    REQUIRE(l.frame == CellFrame::error);
    REQUIRE(l.state_alarm);

    // Selected: the only filled cell.
    ctx.selected = true;
    REQUIRE(pun::ui::cell_look(t, ctx).selected);

    // Source tags.
    REQUIRE(pun::ui::source_text(TrackSource::mono(2)) == "IN 3");
    REQUIRE(pun::ui::source_text(TrackSource::master()) == "MST");
    REQUIRE(pun::ui::source_text(TrackSource::none()).empty());
    REQUIRE(pun::ui::meter_segments_lit(0.0f) == 0);
    REQUIRE(pun::ui::meter_segments_lit(db(-50.0f)) == 0);
    REQUIRE(pun::ui::meter_segments_lit(db(-47.0f)) == 1);
    REQUIRE(pun::ui::meter_segments_lit(db(-1.0f)) == 7);
}

TEST_CASE("tracks row: a take that could not be copied is the cell's error until the next take", "[ui][tracks]")
{
    pun::ui::ViewState s;
    using pun::engine::Event;
    (void)fold_event(s, Event::make_take(3, pun::engine::TakeResult::lost, 4, 0, 0));
    REQUIRE(s.tracks[3].take_lost);
    (void)fold_event(s, Event::make_take_armed(3, true, 4, 4));
    REQUIRE_FALSE(s.tracks[3].take_lost);
    (void)fold_event(s, Event::make_take(3, pun::engine::TakeResult::lost, 4, 0, 0));
    (void)fold_event(s, Event::make_take(3, pun::engine::TakeResult::kept, 4, 100, 100));
    REQUIRE_FALSE(s.tracks[3].take_lost);
    REQUIRE(s.tracks[3].has_sound);
}

TEST_CASE("tracks row: the source choices follow the device's inputs", "[ui][tracks]")
{
    const auto two = pun::ui::source_choices(2);
    std::vector<std::string> names;
    for (const auto& s : two) {
        names.push_back(s.live() ? pun::ui::source_text(s) : "NONE");
    }
    REQUIRE(names == std::vector<std::string>{"NONE", "IN 1", "IN 2", "IN 1-2", "MST"});
    REQUIRE(pun::ui::source_choices(4).size() == 8); // + IN 3, IN 4, IN 3-4
    REQUIRE(pun::ui::source_choices(-1).size() == 5);
    REQUIRE(pun::ui::next_source(TrackSource::none(), 2) == TrackSource::mono(0));
    REQUIRE(pun::ui::next_source(TrackSource::master(), 2) == TrackSource::none());
    REQUIRE(pun::ui::next_source(TrackSource::stereo(6), 2) == TrackSource::none()); // a lost one: back to the start
}

TEST_CASE("tracks row: HoldLatch (SCENES' PUT) is held, or latched by a double tap or the tile", "[ui][tracks]")
{
    pun::ui::HoldLatch m;
    REQUIRE_FALSE(m.active());
    m.key_down(0.0);
    REQUIRE(m.active());
    REQUIRE(m.held());
    m.key_up(300.0);
    REQUIRE_FALSE(m.active());
    // A second press within 400 ms latches; its release keeps it.
    m.key_down(1000.0);
    m.key_up(1100.0);
    m.key_down(1300.0);
    REQUIRE(m.latched());
    m.key_up(1400.0);
    REQUIRE(m.active());
    // The next press unlatches on its release.
    m.key_down(3000.0);
    REQUIRE(m.active());
    m.key_up(3100.0);
    REQUIRE_FALSE(m.active());
    // Presses far apart never latch.
    m.key_down(5000.0);
    m.key_up(5050.0);
    m.key_down(6000.0);
    m.key_up(6050.0);
    REQUIRE_FALSE(m.active());
    // The tile toggles the latch; exit leaves it.
    m.toggle_latch();
    REQUIRE(m.latched());
    m.exit();
    REQUIRE_FALSE(m.active());
}

TEST_CASE("tracks row: MUTE/SOLO cycles OFF, MUTE, SOLO; both on shows MUTE and goes to SOLO", "[ui][tracks][solo]")
{
    using pun::ui::MuteSolo;
    // The cycle (ADR 0332).
    CHECK(pun::ui::next_mute_solo(MuteSolo::off) == MuteSolo::mute);
    CHECK(pun::ui::next_mute_solo(MuteSolo::mute) == MuteSolo::solo);
    CHECK(pun::ui::next_mute_solo(MuteSolo::solo) == MuteSolo::off);
    // What the engine's pair shows: both on shows MUTE.
    CHECK(pun::ui::mute_solo_of(false, false) == MuteSolo::off);
    CHECK(pun::ui::mute_solo_of(true, false) == MuteSolo::mute);
    CHECK(pun::ui::mute_solo_of(false, true) == MuteSolo::solo);
    CHECK(pun::ui::mute_solo_of(true, true) == MuteSolo::mute);
    CHECK(std::string(pun::ui::mute_solo_text(MuteSolo::off)) == "OFF");
    CHECK(std::string(pun::ui::mute_solo_text(MuteSolo::mute)) == "MUTE");
    CHECK(std::string(pun::ui::mute_solo_text(MuteSolo::solo)) == "SOLO");

    // The cell shows it: empty, M, S; both on M.
    TrackView t;
    t.has_sound = true;
    CellContext c;
    CHECK(pun::ui::cell_look(t, c).button == MuteSolo::off);
    t.mute = true;
    CHECK(pun::ui::cell_look(t, c).button == MuteSolo::mute);
    t.solo = true;
    CHECK(pun::ui::cell_look(t, c).button == MuteSolo::mute);
    t.mute = false;
    CHECK(pun::ui::cell_look(t, c).button == MuteSolo::solo);

    // The view model sets the engine's mute and solo as one.
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& cmd) { return engine.push_command(cmd); });
    (void)model.update(0.0);
    const auto pair = [&](std::size_t track) {
        return std::pair{engine.track_channel(track).mute, engine.track_solo(track)};
    };
    REQUIRE(model.cycle_track_mute_solo(2));
    CHECK(pair(2) == std::pair{true, false}); // MUTE
    CHECK(model.state().tracks[2].mute);
    REQUIRE(model.cycle_track_mute_solo(2));
    CHECK(pair(2) == std::pair{false, true}); // SOLO
    CHECK(model.state().tracks[2].solo);
    CHECK_FALSE(model.state().tracks[2].mute);
    CHECK(model.state().any_solo());
    REQUIRE(model.cycle_track_mute_solo(2));
    CHECK(pair(2) == std::pair{false, false}); // OFF
    CHECK_FALSE(model.state().any_solo());
    // Both on (MUTE n then SOLO n, an old set): the next press is SOLO.
    REQUIRE(model.set_track_mute(5, true));
    REQUIRE(model.set_track_solo(5, true));
    REQUIRE(model.cycle_track_mute_solo(5));
    CHECK(pair(5) == std::pair{false, true});
    CHECK_FALSE(model.cycle_track_mute_solo(16));
}
TEST_CASE("tracks row: a soloed track shows S on its button; the tracks its solo silences dim, never red",
          "[ui][tracks][solo]")
{
    TrackView t;
    t.has_sound = true;
    t.out_peak = {db(1.0f), db(1.0f)}; // over 0 dB: the red segment
    CellContext c;
    auto l = pun::ui::cell_look(t, c);
    REQUIRE_FALSE(l.soloed);
    REQUIRE_FALSE(l.solo_dim);
    REQUIRE(l.meter_over);

    // Another track soloed: this one is silenced, so it dims, never red.
    c.any_solo = true;
    l = pun::ui::cell_look(t, c);
    REQUIRE(l.solo_dim);
    REQUIRE_FALSE(l.soloed);
    REQUIRE_FALSE(l.meter_over);
    REQUIRE(l.meter_lit == tracks::meter_segments); // the level still shows, dimmed

    // Soloed itself: the filled S, heard, not dimmed.
    t.solo = true;
    l = pun::ui::cell_look(t, c);
    REQUIRE(l.soloed);
    REQUIRE_FALSE(l.solo_dim);
    REQUIRE(l.meter_over);

    // Muted: MUTE says why it is quiet (mute wins), not the dim.
    t.solo = false;
    t.mute = true;
    l = pun::ui::cell_look(t, c);
    REQUIRE(l.muted);
    REQUIRE_FALSE(l.solo_dim);
    REQUIRE(l.meter_hollow);
    t.solo = true; // muted and soloed: still silent (the button shows M)
    l = pun::ui::cell_look(t, c);
    REQUIRE(l.muted);
    REQUIRE(l.soloed);
    REQUIRE_FALSE(l.solo_dim);

    // The rule itself.
    TrackView plain;
    REQUIRE_FALSE(pun::ui::solo_silenced(plain, false));
    REQUIRE(pun::ui::solo_silenced(plain, true));
    plain.solo = true;
    REQUIRE_FALSE(pun::ui::solo_silenced(plain, true));
    plain.solo = false;
    plain.mute = true;
    REQUIRE_FALSE(pun::ui::solo_silenced(plain, true));
}

TEST_CASE("tracks row: the view model polls every track's SOLO and sets it at once", "[ui][tracks][solo]")
{
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });
    (void)model.update(0.0);
    REQUIRE_FALSE(model.state().any_solo());

    // From elsewhere: within a poll.
    REQUIRE(engine.set_track_solo(4, true));
    (void)model.update(300.0);
    REQUIRE(model.state().tracks[4].solo);
    REQUIRE(model.state().any_solo());

    // The row's: in the engine and shown at once; solos add up.
    REQUIRE(model.set_track_solo(2, true));
    REQUIRE(engine.track_solo(2));
    REQUIRE(model.state().tracks[2].solo);
    REQUIRE_FALSE(model.set_track_solo(16, true));
    REQUIRE(model.set_track_solo(2, false));
    REQUIRE(model.set_track_solo(4, false));
    REQUIRE_FALSE(engine.any_track_solo());
    REQUIRE_FALSE(model.state().any_solo());

    REQUIRE(model.set_track_solo(3, true));

    // A deleted track's solo goes with it.
    REQUIRE(model.delete_track(3));
    REQUIRE_FALSE(model.state().tracks[3].solo);
    REQUIRE_FALSE(engine.track_solo(3));
}

TEST_CASE("tracks row: every row action has a name MIDI learn binds, and back", "[ui][tracks]")
{
    std::vector<RowAction> all;
    for (int n = 1; n <= 16; ++n) {
        all.push_back({RowActionKind::select, n});
        all.push_back({RowActionKind::mute, n});
        all.push_back({RowActionKind::solo, n});
        all.push_back({RowActionKind::mute_solo, n}); // ADR 0332
    }
    for (int n = 1; n <= 8; ++n) {
        all.push_back({RowActionKind::slot, n});
    }
    for (const auto k : {RowActionKind::prev, RowActionKind::next, RowActionKind::scroll_left,
                         RowActionKind::scroll_right, RowActionKind::add,
                         RowActionKind::mute_selected, RowActionKind::edit, RowActionKind::duplicate}) {
        all.push_back({k, 0});
    }
    REQUIRE(pun::ui::row_action_name({RowActionKind::duplicate, 0}) == "track_duplicate"); // issue #233
    for (const auto& a : all) {
        const auto name = pun::ui::row_action_name(a);
        CAPTURE(name);
        REQUIRE(name.starts_with("track_"));
        REQUIRE(pun::ui::parse_row_action(name) == a);
    }
    REQUIRE(pun::ui::row_action_name({RowActionKind::select, 3}) == "track_select_3");
    REQUIRE(pun::ui::row_action_name({RowActionKind::solo, 12}) == "track_solo_12"); // issue #177
    REQUIRE(pun::ui::row_action_name({RowActionKind::mute_solo, 12}) == "track_mute_solo_12");
    REQUIRE(pun::ui::parse_row_action("track_mute_solo_3") == RowAction{RowActionKind::mute_solo, 3});
    REQUIRE(pun::ui::parse_row_action("track_mute_3") == RowAction{RowActionKind::mute, 3});
    REQUIRE_FALSE(pun::ui::parse_row_action("track_mute_solo_17"));
    // ADR 0332: the modes are gone.
    REQUIRE_FALSE(pun::ui::parse_row_action("track_mute_mode"));
    REQUIRE_FALSE(pun::ui::parse_row_action("track_solo_mode"));
    REQUIRE_FALSE(pun::ui::parse_row_action("track_solo_17"));
    REQUIRE_FALSE(pun::ui::parse_row_action("track_select_17"));
    REQUIRE_FALSE(pun::ui::parse_row_action("track_slot_9"));
    REQUIRE_FALSE(pun::ui::parse_row_action("track_select_x"));
    REQUIRE_FALSE(pun::ui::parse_row_action("play"));
    REQUIRE_FALSE(pun::ui::parse_row_action("track_"));
}

TEST_CASE("tracks row: an old mapping's MUTE MODE and SOLO MODE bindings are dropped", "[ui][tracks]")
{
    // ADR 0332: the modes are gone; MUTE n and SOLO n stay.
    namespace e = pun::engine;
    e::Mapping m;
    m.bindings.push_back({"key:`", e::app_action("track_mute_mode")});
    m.bindings.push_back({"midi:ch1:note:36", e::app_action("track_mute_3")});
    m.bindings.push_back({"midi:ch1:note:37", e::app_action("track_solo_mode")});
    m.bindings.push_back({"midi:ch1:note:38", e::app_action("track_solo_3")});
    m.bindings.push_back({"key:A", e::play_note_action(60)});
    REQUIRE(pun::ui::drop_mode_actions(m) == 2);
    REQUIRE(m.bindings.size() == 3);
    CHECK(m.bindings[0].action.app == "track_mute_3");
    CHECK(m.bindings[1].action.app == "track_solo_3");
    CHECK(m.bindings[2].action.type == e::ActionType::play_note);
    CHECK(pun::ui::drop_mode_actions(m) == 0); // a second pass changes nothing
}
TEST_CASE("tracks row: typing a name", "[ui][tracks]")
{
    pun::ui::NameTyping t;
    REQUIRE_FALSE(t.key('A'));
    t.begin("");
    REQUIRE_FALSE(t.key(' ')); // not first
    for (const char c : std::string("bass_a-2.#")) {
        REQUIRE(t.key(c));
    }
    REQUIRE_FALSE(t.key('!'));
    REQUIRE(t.text() == "BASS_A-2.#");
    t.backspace();
    REQUIRE(t.key(' '));
    REQUIRE(t.commit() == "BASS_A-2."); // trailing spaces go
    REQUIRE_FALSE(t.active());
    t.begin("0123456789ABCDEF");
    REQUIRE_FALSE(t.key('X')); // 16 at most
    t.cancel();
    REQUIRE_FALSE(t.active());
    REQUIRE(t.text().empty());
}

TEST_CASE("tracks row: the edit strip fits the row at 1280 and shows the swatches where they fit", "[ui][tracks]")
{
    for (const int width : {960, 1024, 1440, 1920, 2580}) {
        CAPTURE(width);
        const auto l = pun::ui::layout_edit_strip(width, pun::ui::frame::tracks_row_height);
        REQUIRE(l.swatches == (width >= 1440));
        REQUIRE(l.del.right() <= width);
        REQUIRE(l.del.w == 2 * pun::ui::min_target_px);
        REQUIRE(l.done.h == tracks::cell_h);
        REQUIRE(l.label_y >= 0);
        const std::vector<pun::ui::Rect> parts{l.done, l.name, l.colour,     l.source,     l.monitor, l.mute_solo,
                                               l.move_left, l.move_right, l.dup, l.del}; // dup: issue #233
        for (std::size_t i = 0; i < parts.size(); ++i) {
            REQUIRE(parts[i].h >= pun::ui::min_target_px);
            REQUIRE(parts[i].w >= pun::ui::min_target_px);
            REQUIRE(parts[i].bottom() <= tracks::cell_h);
            if (i > 0) {
                REQUIRE(parts[i].x >= parts[i - 1].right()); // left to right, no overlap
            }
        }
        if (l.swatches) {
            REQUIRE(l.swatch[7].right() == l.colour.right());
            REQUIRE(l.swatch[0].w >= pun::ui::min_target_px);
        }
    }
}

TEST_CASE("tracks row: the view model polls every track's sound, MUTE and source, and sets them at once",
          "[ui][tracks]")
{
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    std::vector<pun::engine::Command> sent;
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) {
        sent.push_back(c);
        return engine.push_command(c);
    });
    (void)model.update(0.0);
    REQUIRE(model.state().track_count == 16);

    // Settings from elsewhere show within a poll.
    REQUIRE(engine.set_track_mute(5, true));
    REQUIRE(engine.set_track_source(6, TrackSource::stereo(0)));
    REQUIRE(engine.set_track_monitor(6, true));
    (void)model.update(300.0);
    REQUIRE(model.state().tracks[5].mute);
    REQUIRE(model.state().tracks[6].source == TrackSource::stereo(0));
    REQUIRE(model.state().tracks[6].monitor);

    // The row's commands: in the engine, and shown at once.
    REQUIRE(model.set_track_mute(2, true));
    REQUIRE(engine.track_channel(2).mute);
    REQUIRE(model.state().tracks[2].mute);
    REQUIRE(model.set_track_source(2, TrackSource::master()));
    REQUIRE(engine.track_status(2).source == TrackSource::master());
    REQUIRE(model.state().tracks[2].source == TrackSource::master());
    REQUIRE(model.set_track_monitor(2, true));
    REQUIRE(model.state().tracks[2].monitor);
    REQUIRE_FALSE(model.set_track_mute(16, true));
    REQUIRE(model.stop_track_clip(2));
    REQUIRE(sent.back().type == pun::engine::CommandType::play_clip);
    REQUIRE((model.update(320.0) & pun::ui::dirty_tracks) != 0);

    // The device's inputs.
    model.report_input_channels(4);
    REQUIRE(model.state().input_channels == 4);

    // Selection is the engine's.
    REQUIRE(model.select_track(3));
    (void)model.update(340.0);
    REQUIRE(model.state().selected == 3);
}

TEST_CASE("tracks row: the debug demo shows every cell state", "[ui][tracks]")
{
    pun::ui::ViewState s;
    pun::ui::demo_track_states(s, 1234.0);
    CellContext ctx;
    ctx.input_channels = s.input_channels;
    std::vector<CellFrame> frames;
    bool error = false, lost = false, muted = false, armed = false, empty = false, listening = false, rec = false;
    for (std::size_t t = 0; t < pun::ui::demo_track_count; ++t) {
        const auto l = pun::ui::cell_look(s.tracks[t], ctx);
        error = error || l.frame == CellFrame::error;
        lost = lost || l.frame == CellFrame::dotted;
        rec = rec || l.frame == CellFrame::doubled;
        muted = muted || l.muted;
        armed = armed || l.state == "ARMED";
        empty = empty || l.state == "NO SOURCE";
        listening = listening || l.state == "LISTENING";
    }
    REQUIRE((error && lost && rec && muted && armed && empty && listening));
    REQUIRE(std::string(pun::ui::demo_track_name(1)) == "BASS_LOOP");
}

TEST_CASE("tracks row: delete clears the engine track's sound, so + ADD taking it again gives an empty track",
          "[ui][tracks]")
{
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });
    engine.publish(0, pun::test::sampler_snapshot(pun::test::dc_sample(0.25f, 4800), 60, {}, 0.0, 0.5f));
    engine.publish(1, pun::test::sampler_snapshot(pun::test::dc_sample(0.5f, 4800), 60, {}, 0.0, 0.5f));
    TrackList list(16, 2);
    REQUIRE(list.engine_track(1) == 1);
    REQUIRE(model.set_track_source(1, TrackSource::stereo(0)));
    (void)model.update(0.0);
    REQUIRE(model.state().tracks[0].has_sound);
    REQUIRE(model.state().tracks[1].has_sound);
    const auto sound0 = engine.playing_sound(0, pun::engine::SoundSlot::a);

    // Delete (as the edit strip's check does), then + ADD.
    REQUIRE(model.delete_track(list.engine_track(1)));
    REQUIRE(list.remove(1));
    CHECK_FALSE(model.state().tracks[1].has_sound); // at once
    const auto added = list.add();
    REQUIRE(added);
    REQUIRE(list.engine_track(*added) == 1); // the same engine track again

    // An empty track: no sound (dashed), listening to nothing; the master
    // and the other track as they were.
    (void)model.update(300.0);
    CHECK_FALSE(model.state().tracks[1].has_sound);
    CHECK(engine.playing_sound(1, pun::engine::SoundSlot::a) == nullptr);
    CHECK(engine.playing_sound(1, pun::engine::SoundSlot::b) == nullptr);
    CHECK(model.state().tracks[1].source == TrackSource::none());
    CHECK(model.state().tracks[0].has_sound);
    CHECK(engine.playing_sound(0, pun::engine::SoundSlot::a) == sound0);
    CHECK(engine.master_gain() == 0.5f);
    CHECK_FALSE(model.delete_track(16));
}

TEST_CASE("tracks row: DUPLICATE's place, colour and name for the copy", "[ui][tracks][duplicate]")
{
    // Issue #233 (ADR 0268, 0269): the lowest free engine track, right after
    // the original, the first unused colour, "BASS 2".
    TrackList list(16, 4); // engine tracks 0-3 at positions 0-3
    REQUIRE(list.remove(1)); // engine track 1 is free again
    REQUIRE(list.free_track() == 1u);
    list.rename(2, "BASS");
    REQUIRE(list.name(1) == "BASS");
    list.set_colour(0, 1); // engine track 1's own colour is in use: the copy gets 0
    const auto colour_free = [&] {
        std::array<bool, tracks::colours> used{};
        for (std::size_t p = 0; p < list.count(); ++p) {
            used[list.colour_at(p)] = true;
        }
        for (std::size_t c = 0; c < used.size(); ++c) {
            if (!used[c]) {
                return static_cast<std::uint8_t>(c);
            }
        }
        return std::uint8_t{0};
    }();

    CHECK(pun::ui::duplicate_name(list, 1) == "BASS 2");
    const auto serial = list.serial();
    const auto pos = list.insert_after(1, 1);
    REQUIRE(pos == 2u); // right after BASS
    CHECK(list.engine_track(2) == 1);
    CHECK(list.engine_track(3) == 3); // the rest moved one right
    CHECK(list.count() == 4);
    CHECK(colour_free == 0);
    CHECK(list.colour(1) == colour_free);
    CHECK(list.serial() != serial);
    CHECK_FALSE(list.insert_after(0, 1)); // on the row already
    CHECK_FALSE(list.insert_after(0, 16)); // out of range
    list.rename(1, pun::ui::duplicate_name(list, 1));
    CHECK(list.name(2) == "BASS 2");

    // " 3" while " 2" is taken; a copy of the copy too.
    CHECK(pun::ui::duplicate_name(list, 1) == "BASS 3");
    CHECK(pun::ui::duplicate_name(list, 2) == "BASS 2 2");
    // A default name copies as it reads.
    CHECK(pun::ui::duplicate_name(list, 0) == "TRACK 01 2");

    // Within the 16 characters: the base is cut (and its trailing spaces).
    list.rename(0, "AMEN_BREAK_170BP");
    REQUIRE(list.name(0).size() == tracks::name_max);
    CHECK(pun::ui::duplicate_name(list, 0) == "AMEN_BREAK_170 2");
    list.rename(0, "ABCDEFGHIJKLM  X");
    CHECK(pun::ui::duplicate_name(list, 0) == "ABCDEFGHIJKLM 2"); // "ABCDEFGHIJKLM " cut, its space dropped
    {
        // " 2" to " 9" taken: " 10" needs one more character of the base.
        TrackList big(16, 9);
        big.rename(0, "ABCDEFGHIJKLMNOP");
        for (std::size_t n = 2; n <= 9; ++n) {
            big.rename(n - 1, "ABCDEFGHIJKLMN " + std::to_string(n));
        }
        CHECK(pun::ui::duplicate_name(big, 0) == "ABCDEFGHIJKLM 10");
    }

    // Full: no free track.
    TrackList full(16, 16);
    CHECK(full.full());
    CHECK_FALSE(full.free_track());
    CHECK(pun::ui::tracks_in_use_note(full) == "16 TRACKS IN USE");
}

TEST_CASE("tracks row: DUPLICATE's notes", "[ui][tracks][duplicate]")
{
    using E = pun::engine::Engine::DuplicateError;
    CHECK(pun::ui::duplicate_note("BASS", 0) == "BASS DUPLICATED \xc2\xb7 MUTED");
    CHECK(pun::ui::duplicate_note("BASS", 1) == "BASS DUPLICATED \xc2\xb7 MUTED \xc2\xb7 1 MODULATION NOT COPIED");
    CHECK(pun::ui::duplicate_note("BASS", 3) == "BASS DUPLICATED \xc2\xb7 MUTED \xc2\xb7 3 MODULATIONS NOT COPIED");
    CHECK(pun::ui::duplicate_refusal(E::dst_recording) == "CAN'T DUPLICATE WHILE RECORDING");
    CHECK(pun::ui::duplicate_refusal(E::queue_full) == "DUPLICATE INCOMPLETE: ENGINE BUSY");
    CHECK(pun::ui::duplicate_refusal(E::out_of_range) == "CAN'T DUPLICATE: NO SUCH TRACK");
    CHECK(pun::ui::duplicate_refusal(E::same_track) == "CAN'T DUPLICATE A TRACK ONTO ITSELF");
    CHECK(pun::ui::duplicate_refusal(E::none).empty());
}

TEST_CASE("tracks row: the view model's DUPLICATE shows the copy muted at once; refusals change nothing",
          "[ui][tracks][duplicate]")
{
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });
    engine.publish(0, pun::test::sampler_snapshot(pun::test::dc_sample(0.25f, 4800), 60, {}, 0.0, 0.5f));
    REQUIRE(model.set_track_source(0, TrackSource::stereo(2)));
    REQUIRE(model.set_track_monitor(0, true));
    REQUIRE(model.set_track_solo(0, true));
    (void)model.update(0.0);
    REQUIRE(model.state().tracks[0].has_sound);
    REQUIRE_FALSE(model.state().tracks[1].has_sound);

    const auto r = model.duplicate_track(0, 1);
    REQUIRE(r.ok);
    CHECK(r.mod_dropped.empty());
    // At once, before a poll.
    const auto& copy = model.state().tracks[1];
    CHECK(copy.has_sound);
    CHECK(copy.mute);
    CHECK_FALSE(copy.solo);
    CHECK(copy.source == TrackSource::stereo(2));
    CHECK(copy.monitor);
    CHECK(model.state().selected == 0); // the row selects the copy, not the view model
    // And the polls agree.
    (void)model.update(300.0);
    CHECK(model.state().tracks[1].has_sound);
    CHECK(model.state().tracks[1].mute);
    CHECK_FALSE(model.state().tracks[1].solo);
    CHECK(engine.track_channel(1).mute);
    CHECK(model.state().tracks[0].solo); // the original as it was
    CHECK_FALSE(model.state().tracks[0].mute);

    // Refused: nothing changed.
    CHECK(model.duplicate_track(0, 0).error == pun::engine::Engine::DuplicateError::same_track);
    CHECK(model.duplicate_track(0, 16).error == pun::engine::Engine::DuplicateError::out_of_range);
    CHECK_FALSE(model.state().tracks[2].mute);
}
