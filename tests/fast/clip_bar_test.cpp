// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The CLIP BAR (issue #85, ADR 0056): its layout at 64 / 220 / 400 at the
// 1280 and 1920 widths (16 cells of at least 44 px, 3 / 5 / 6 rows), its
// rows (USED with heard pitches and + ROW, SCALE, KEYS), the cells (start,
// tie, heard, past the end, playhead, sounding), the drag's axis, the text,
// the bar's own state (the view in half pages, ADR 0190, and FOLLOW, the
// edge hold of a length drag, the two-step CLEAR ALL, the undo
// line and a copy's line), the height that grows with REC and folds a bar
// later, the learn names; and the view model against an engine: launch,
// edits, undo / redo, a clip kept when the track changes, a copy of a
// shared clip and back, LINKED, + ADD LAST and the heard notes, REC.

#include "support/offline_render.hpp"

#include <pun/engine/engine.hpp>
#include <pun/ui/clip_bar.hpp>
#include <pun/ui/view_model.hpp>
#include <pun/ui/view_state.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <set>

using pun::engine::ClipContents;
using pun::engine::ClipEdit;
using pun::engine::ClipNote;
using pun::engine::Command;
using pun::engine::StepLength;
using pun::engine::TransportAction;
using pun::ui::BottomHeight;
using pun::ui::ClipBarHeight;
using pun::ui::ClipBarUi;
using pun::ui::ClipRow;
using pun::ui::RowsMode;
using pun::ui::RunPlace;
using pun::ui::StepKind;
using pun::ui::StepLook;

namespace {

ClipNote note(std::uint8_t pitch, std::uint32_t step, std::uint32_t steps, std::uint8_t velocity = 100)
{
    ClipNote n;
    n.pitch = pitch;
    n.start = step * 240;
    n.length = steps * 240;
    n.velocity = velocity;
    return n;
}

bool overlaps(const pun::ui::Rect& a, const pun::ui::Rect& b)
{
    return !a.empty() && !b.empty() && a.x < b.right() && b.x < a.right() && a.y < b.bottom() && b.y < a.bottom();
}

bool inside(const pun::ui::Rect& r, int w, int h)
{
    return r.x >= 0 && r.y >= 0 && r.right() <= w && r.bottom() <= h;
}

void render(pun::engine::Engine& engine, std::int64_t frames, pun::test::Script script = {})
{
    pun::test::OfflineRenderOptions o;
    o.channels = 1;
    o.blocks = pun::test::BlockSizes::fixed(512);
    o.script = std::move(script);
    (void)pun::test::render_offline(engine, frames, o);
}

} // namespace

TEST_CASE("clip bar: the layout keeps 44 px targets at 1280 and 1920 at every height", "[ui][clip_bar]")
{
    // The bottom row's content: the window less the 184 px switcher.
    for (const int width : {1280 - 184, 1366 - 184, 1920 - 184, 2560 - 184}) {
        CAPTURE(width);
        for (const std::size_t cells : {std::size_t{16}, std::size_t{12}}) {
            const auto l = pun::ui::layout_clip_bar(width, BottomHeight::normal, cells);
            CAPTURE(cells);
            REQUIRE(l.cells == cells);
            CHECK(l.rows == 3); // 0056: 220 fits 3 rows
            CHECK(l.cell_w >= pun::ui::min_target_px);
            CHECK(l.cell_w <= (cells == 12 ? 88 : 66));
            // The cells end inside the grid, the grid between the panels.
            CHECK(l.cell(0, cells - 1).right() <= l.grid.right());
            CHECK(l.grid.x >= l.name.right());
            CHECK(l.grid.right() <= l.rec.x);
            for (const auto& t : l.header) {
                CHECK(t.w >= pun::ui::min_target_px);
                CHECK(t.h == pun::ui::min_target_px);
                CHECK(inside(t, width, 220));
            }
            for (const auto& r : {l.name, l.share, l.launch_q, l.hum, l.new_clip, l.keep, l.recent, l.rec, l.add_last, l.mode,
                                  l.input_q}) {
                CHECK(inside(r, width, 220));
                CHECK(r.w >= pun::ui::min_target_px);
                CHECK(r.h >= pun::ui::min_target_px);
            }
            CHECK_FALSE(overlaps(l.share, l.new_clip));
            // HUM (issue #360): over RECENT, beside LAUNCH Q.
            CHECK(l.hum.x >= l.launch_q.right());
            CHECK(l.launch_q.x >= l.share.right());
            CHECK(l.hum.x == l.recent.x);
            CHECK(l.hum.right() == l.name.right());
            CHECK(l.hum.bottom() <= l.recent.y);
            CHECK(l.info.bottom() <= l.hum.y);
            CHECK_FALSE(overlaps(l.rec, l.undo_line));
            CHECK_FALSE(overlaps(l.undo_line, l.mode));
            // Issue #459 (ADR 0481): no UNDO / REDO tiles; REC and + ADD LAST
            // take their row up to square, the undo line the rest.
            CHECK(l.rec.h >= 96);
            CHECK((l.rec.h <= l.rec.w || l.rec.h == 96));
            CHECK(l.add_last.h == l.rec.h);
            CHECK(l.undo_line.y == l.rec.bottom() + pun::ui::clip_bar::tile_gap);
            CHECK(l.undo_line.bottom() + pun::ui::clip_bar::tile_gap == l.mode.y);
            CHECK(l.undo_line.h >= pun::ui::clip_bar::undo_line_height);
            CHECK(l.cell(2, 0).bottom() <= 220 - pun::ui::clip_bar::pad);
            // Cells never overlap; a beat's gap is wider than a step's.
            for (std::size_t i = 1; i < cells; ++i) {
                CHECK(l.cell_x(i) >= l.cell_x(i - 1) + l.cell_w);
            }
            const std::size_t beat = cells == 12 ? 3 : 4;
            CHECK(l.cell_x(beat) - l.cell_x(beat - 1) > l.cell_x(1) - l.cell_x(0));
            // A point in a cell finds it; the gap finds nothing.
            const auto c = l.cell(1, 5);
            REQUIRE(l.cell_at(c.x + 2, c.y + 2));
            CHECK(*l.cell_at(c.x + 2, c.y + 2) == std::make_pair(std::size_t{1}, std::size_t{5}));
            CHECK_FALSE(l.cell_at(c.x - 1, c.y + 2));
        }
        // 400: 5 rows and the lane (0056), 6 rows with the lane off.
        const auto grown = pun::ui::layout_clip_bar(width, BottomHeight::grown, 16, true);
        CHECK(grown.rows == 5);
        REQUIRE_FALSE(grown.lane.empty());
        CHECK(grown.lane.bottom() <= 400 - pun::ui::clip_bar::pad);
        CHECK(grown.lane.y >= grown.cell(4, 0).bottom());
        CHECK(inside(grown.hum, width, 400));
        CHECK(grown.hum.w >= pun::ui::min_target_px);
        CHECK(grown.hum.h >= pun::ui::min_target_px);
        CHECK(inside(grown.lane_toggle, width, 400));
        CHECK(grown.lane_toggle.h >= pun::ui::min_target_px);
        const auto six = pun::ui::layout_clip_bar(width, BottomHeight::grown, 16, false);
        CHECK(six.rows == 6);
        CHECK(six.lane.empty());
        CHECK(six.cell(5, 0).bottom() <= 400 - pun::ui::clip_bar::pad);
        // 64: the name, the overview lane, REC, + ADD LAST and HEIGHT.
        const auto folded = pun::ui::layout_clip_bar(width, BottomHeight::folded);
        CHECK(folded.rows == 0);
        for (const auto& r : {folded.name, folded.overview, folded.hum, folded.rec, folded.add_last, folded.height_tile}) {
            CHECK(inside(r, width, 64));
            CHECK(r.h >= pun::ui::min_target_px);
            CHECK(r.w >= pun::ui::min_target_px);
        }
        CHECK(folded.overview.right() <= folded.hum.x);
        CHECK(folded.hum.right() <= folded.rec.x);
        CHECK(folded.rec.right() <= folded.add_last.x);
        CHECK(folded.add_last.right() <= folded.height_tile.x);
        CHECK(folded.overview.w > 400);
    }
    // At 1920 the cells are near 0056's 66 px and the panels its 264 / 258.
    const auto wide = pun::ui::layout_clip_bar(1920 - 184, BottomHeight::normal);
    CHECK(wide.cell_w >= 60);
    CHECK(wide.name.w == 264);
    CHECK(wide.rec.right() - wide.rec.x + wide.add_last.w + pun::ui::clip_bar::tile_gap == 258);
}

TEST_CASE("clip bar: rows are USED with heard pitches and + ROW, SCALE, or KEYS", "[ui][clip_bar]")
{
    ClipContents c;
    c.beats = 4;
    c.notes = {note(60, 0, 1), note(67, 4, 2), note(63, 8, 1)};
    c.rows = {72};
    c = pun::engine::normalize(c);
    const std::vector<ClipNote> heard{note(65, 2, 1), note(60, 12, 1)};

    const auto used = pun::ui::clip_rows(c, RowsMode::used, 60, heard);
    REQUIRE(used.size() == 6);
    CHECK(used[0] == ClipRow{72, false, false}); // a + ROW row
    CHECK(used[1] == ClipRow{67, false, false});
    CHECK(used[2] == ClipRow{65, false, true});  // heard only: its label dashed
    CHECK(used[3] == ClipRow{63, false, false});
    CHECK(used[4] == ClipRow{60, false, false});
    CHECK(used[5].plus);
    CHECK(pun::ui::initial_row_offset(used, RowsMode::used, 60) == 0);

    // SCALE: the major scale on the root over two octaves, high to low.
    const auto scale = pun::ui::clip_rows(c, RowsMode::scale, 60, heard);
    REQUIRE(scale.size() == 15);
    CHECK(scale.front().pitch == 84);
    CHECK(scale.back().pitch == 60);
    CHECK(std::none_of(scale.begin(), scale.end(), [](const ClipRow& r) { return r.pitch == 61 || r.pitch == 63; }));

    // KEYS: chromatic; it opens on the root's octave (B at the top).
    const auto keys = pun::ui::clip_rows(c, RowsMode::keys, 62, heard);
    REQUIRE(keys.size() == 128);
    const auto offset = pun::ui::initial_row_offset(keys, RowsMode::keys, 62);
    CHECK(keys[offset].pitch == 71);
}

TEST_CASE("clip bar: a note is one run from its start through its last tie, open at page edges", "[ui][clip_bar]")
{
    // mark_runs alone: back-to-back notes stay separate runs.
    const auto look = [](StepKind k) {
        StepLook l;
        l.kind = k;
        return l;
    };
    std::vector<StepLook> row{look(StepKind::start), look(StepKind::start), look(StepKind::tie),
                              look(StepKind::off),   look(StepKind::start), look(StepKind::tie),
                              look(StepKind::tie),   look(StepKind::heard)};
    row[5].sounding = true;
    pun::ui::mark_runs(row, false);
    CHECK(row[0].run == RunPlace::alone);
    CHECK(row[1].run == RunPlace::start);
    CHECK(row[2].run == RunPlace::end);
    CHECK(row[3].run == RunPlace::none);
    CHECK(row[4].run == RunPlace::start);
    CHECK(row[5].run == RunPlace::middle);
    CHECK(row[6].run == RunPlace::end);
    CHECK(row[7].run == RunPlace::none);
    CHECK((row[4].sounding && row[5].sounding && row[6].sounding));
    CHECK_FALSE((row[0].sounding || row[1].sounding || row[2].sounding));
    CHECK(pun::ui::joined_right(RunPlace::start));
    CHECK_FALSE(pun::ui::joined_left(RunPlace::start));
    CHECK(pun::ui::joined_left(RunPlace::end));
    CHECK_FALSE(pun::ui::joined_right(RunPlace::alone));

    // A note over a page edge: open right on its page, open left on the next.
    ClipContents c;
    c.beats = 8;
    c.notes = {note(60, 14, 4, 100), note(60, 20, 1, 90)};
    c = pun::engine::normalize(c);
    const auto p0 = pun::ui::row_cells(c, ClipRow{60}, 0, 16, {}, std::nullopt, false);
    CHECK(p0[14].run == RunPlace::start);
    CHECK(p0[15].run == RunPlace::middle);
    CHECK(p0[15].open_right);
    CHECK_FALSE(p0[14].open_right);
    const auto p1 = pun::ui::row_cells(c, ClipRow{60}, 16, 16, {}, std::nullopt, false);
    CHECK(p1[0].kind == StepKind::tie);
    CHECK(p1[0].open_left);
    CHECK(p1[0].run == RunPlace::middle);
    CHECK(p1[1].run == RunPlace::end);
    CHECK_FALSE(p1[1].open_left);
    CHECK(p1[2].run == RunPlace::none);
    CHECK(p1[4].run == RunPlace::alone);
    // A one-step note in the page's last cell isn't open.
    ClipContents e;
    e.beats = 8;
    e.notes = {note(60, 15, 1, 100), note(60, 16, 1, 100)};
    e = pun::engine::normalize(e);
    const auto q0 = pun::ui::row_cells(e, ClipRow{60}, 0, 16, {}, std::nullopt, false);
    CHECK(q0[15].run == RunPlace::alone);
    CHECK_FALSE(q0[15].open_right);
    CHECK_FALSE(pun::ui::row_cells(e, ClipRow{60}, 16, 16, {}, std::nullopt, false)[0].open_left);
}

TEST_CASE("clip bar: cells show starts, ties, heard notes, the end, the playhead and what sounds", "[ui][clip_bar]")
{
    ClipContents c;
    c.beats = 4;
    c.notes = {note(60, 0, 3, 64), note(60, 6, 1, 127)};
    c.notes[1].accent = true;
    c.notes.push_back(ClipNote{62, 250, 240, 90, false}); // off the grid
    c = pun::engine::normalize(c);
    const std::vector<ClipNote> heard{note(60, 4, 1, 80)};

    const auto cells = pun::ui::row_cells(c, ClipRow{60}, 0, 16, heard, std::uint32_t{1}, true);
    REQUIRE(cells.size() == 16);
    CHECK(cells[0].kind == StepKind::start);
    CHECK(cells[0].velocity == 64);
    CHECK(cells[1].kind == StepKind::tie);
    CHECK(cells[1].playhead);
    CHECK(cells[1].sounding);
    CHECK_FALSE(cells[0].playhead);
    CHECK(cells[2].kind == StepKind::tie);
    CHECK(cells[3].kind == StepKind::off);
    CHECK(cells[4].kind == StepKind::heard);
    CHECK(cells[6].accent);
    const auto off_grid = pun::ui::row_cells(c, ClipRow{62}, 0, 16, {}, std::nullopt, false);
    CHECK(off_grid[1].kind == StepKind::start);
    CHECK_FALSE(off_grid[1].on_grid);

    // Page 2 of a 1-bar clip is past its end; + ROW's cells are dashed.
    CHECK(pun::ui::row_cells(c, ClipRow{60}, 16, 16, {}, std::nullopt, false)[0].kind == StepKind::past_end);
    CHECK(pun::ui::row_cells(c, ClipRow{61, true}, 0, 16, {}, std::nullopt, false)[3].dashed_row);

    CHECK(pun::ui::note_start_step(c, 60, 2) == std::optional<std::uint32_t>(0));
    CHECK(pun::ui::note_start_step(c, 60, 3) == std::nullopt);
    CHECK(pun::ui::step_velocity(c, 60, 6) == 127);

    const auto lane = pun::ui::overview_lane(c);
    REQUIRE(lane.size() == 16);
    CHECK(lane[0] == 64);
    CHECK(lane[1] == 90); // the off-grid note's start
    CHECK(lane[2] == 1);  // a tie
    CHECK(lane[6] == 127);
    CHECK(lane[1 + 12] == 0);

    // Runs (ADR 0153): the 3-step note is start / middle / end and sounds as
    // a whole; the accented one-step note is alone.
    CHECK(cells[0].run == RunPlace::start);
    CHECK(cells[1].run == RunPlace::middle);
    CHECK(cells[2].run == RunPlace::end);
    CHECK(cells[3].run == RunPlace::none);
    CHECK(cells[6].run == RunPlace::alone);
    CHECK(cells[0].sounding);
    CHECK(cells[2].sounding);
    CHECK_FALSE(cells[6].sounding);
    CHECK_FALSE(cells[0].open_left);
    CHECK_FALSE(cells[15].open_right);

    // Pages: 16 cells, 12 for triplets.
    ClipContents t = c;
    t.beats = 8;
    CHECK(pun::ui::page_count(t) == 2);
    t.step = StepLength::eighth_triplet; // 12 steps a bar
    CHECK(pun::ui::cells_per_page(t.step) == 12);
    CHECK(pun::ui::page_count(t) == 2);
    CHECK(pun::ui::page_of_step(t.step, 13) == 1);

    // The drag: the first 8 px decide.
    pun::ui::CellDrag d;
    d.first_length = 2;
    d.first_velocity = 100;
    CHECK(d.decide(3.0f, 5.0f) == pun::ui::CellDrag::Axis::none);
    CHECK(d.decide(9.0f, 2.0f) == pun::ui::CellDrag::Axis::length);
    CHECK(d.decide(0.0f, 50.0f) == pun::ui::CellDrag::Axis::length); // decided stays
    CHECK(d.length_for(3) == 5);
    CHECK(d.length_for(-9) == 1);
    pun::ui::CellDrag v;
    v.first_velocity = 100;
    CHECK(v.decide(2.0f, -9.0f) == pun::ui::CellDrag::Axis::velocity);
    CHECK(v.velocity_for(-150.0f) == 127);
    CHECK(v.velocity_for(150.0f) == 1);
    CHECK(v.velocity_for(-30.0f) > 100);
}

TEST_CASE("clip bar: text, pages, CLEAR ALL, the undo line and a copy's line", "[ui][clip_bar]")
{
    ClipContents c;
    c.beats = 16;
    c.notes = {note(60, 0, 1)};
    CHECK(pun::ui::clip_info(c) == "4 BARS \xc2\xb7 1/16 \xc2\xb7 1 NOTE");
    CHECK(pun::ui::step_position(StepLength::sixteenth, 0) == "1.1.1");
    CHECK(pun::ui::step_position(StepLength::sixteenth, 22) == "2.2.3");
    CHECK(pun::ui::step_position(StepLength::eighth_triplet, 4) == "1.2.2");
    CHECK(pun::ui::edit_label(ClipEdit::toggle(67, 2), StepLength::sixteenth) == "TAP G3 1.1.3");
    CHECK(pun::ui::edit_label(ClipEdit::transpose_by(1), StepLength::sixteenth) == "TRANS +1");
    CHECK(pun::ui::rec_state_text(true, false, false, 3, pun::engine::RecordMode::overdub) == "ARMED \xc2\xb7 3 TO GO");
    CHECK(pun::ui::rec_state_text(false, true, false, 0, pun::engine::RecordMode::replace) == "REC \xc2\xb7 REPL");
    CHECK(pun::ui::rec_state_text(false, false, false, 0, pun::engine::RecordMode::overdub) == "STARTS AT BAR LINE");
    CHECK(pun::ui::next_step(StepLength::thirty_second_triplet) == StepLength::sixteenth);
    CHECK(pun::ui::next_length(16, 4) == 32); // 4 bars -> 8 (in beats)
    CHECK(pun::ui::next_length(64, 4) == 4);  // 16 bars -> 1
    CHECK(pun::ui::next_quantize(pun::engine::LaunchQuantize::immediate) == pun::engine::LaunchQuantize::project);
    CHECK(pun::ui::kept_when(0, 12 * 60 * 1000) == "12 MIN AGO");
    CHECK(pun::ui::kept_when(0, 26 * 3600 * 1000) == "YESTERDAY");

    ClipBarUi ui;
    ui.clip_changed(5);
    // FOLLOW turns whole views with the playhead; ◀ ▶ (half a page) turn it
    // off (ADR 0190). 4 bars at 1/16: 7 views, 8 steps apart.
    CHECK(ui.follow());
    REQUIRE(pun::ui::view_count(c) == 7);
    ui.update_view(c, 34);
    CHECK(ui.view() == 4); // step 32
    ui.view_by(1, 7);
    CHECK_FALSE(ui.follow());
    CHECK(ui.view() == 5);
    ui.view_by(2, 7);
    CHECK(ui.view() == 0); // wraps
    ui.update_view(c, 50);
    CHECK(ui.view() == 0); // FOLLOW off: stays
    // Rows scroll within what there is.
    ui.scroll_rows(10, 8, 3);
    CHECK(ui.row_offset() == 5);
    ui.scroll_rows(-9, 8, 3);
    CHECK(ui.row_offset() == 0);
    // CLEAR ALL: two taps; the arm times out after 4 s.
    CHECK_FALSE(ui.tap_clear(0.0));
    CHECK(ui.clear_armed());
    ui.update(4001.0);
    CHECK_FALSE(ui.clear_armed());
    CHECK_FALSE(ui.tap_clear(5000.0));
    CHECK(ui.tap_clear(5500.0));
    // Another clip: the view and rows start over.
    ui.view_by(3, 7);
    ui.clip_changed(6);
    CHECK(ui.view() == 0);
    CHECK_FALSE(ui.row_offset_set());
    ui.continue_with(7); // a copy: nothing starts over
    CHECK(ui.clip() == 7);

    // The undo line names the set's next UNDO (issue #459).
    CHECK(pun::ui::clip_undo_line("") == "NOTHING TO UNDO");
    CHECK(pun::ui::clip_undo_line("TAP G3 1.3.1 CLIP_001") == "UNDO \xe2\x86\x92 TAP G3 1.3.1 CLIP_001");
    ui.copied(9, "CLIP_012", {"T04"});
    CHECK(ui.copy_line(9) == "COPY OF CLIP_012 \xc2\xb7 T04 KEEPS CLIP_012");
    ui.forget_copy(9);
    CHECK(ui.copy_line(9).empty());

    // The learn names round-trip; header tiles have theirs.
    std::set<std::string> names;
    for (std::size_t i = 0; i < pun::ui::clip_bar_action_count; ++i) {
        const auto a = static_cast<pun::ui::ClipBarAction>(i);
        const auto name = pun::ui::clip_bar_action_name(a);
        CHECK(name.starts_with("clip_"));
        CHECK(pun::ui::parse_clip_bar_action(name) == a);
        names.insert(std::string(name));
    }
    CHECK(names.size() == pun::ui::clip_bar_action_count);
    CHECK(pun::ui::clip_bar_action_name(pun::ui::ClipBarAction::hum) == "clip_hum");
    CHECK(pun::ui::clip_bar_action_name(pun::ui::ClipBarAction::text) == "clip_text");
    CHECK_FALSE(pun::ui::parse_clip_bar_action("clip_nothing"));
    CHECK(pun::ui::header_action(pun::ui::ClipHeaderTile::page) == pun::ui::ClipBarAction::follow);
}

TEST_CASE("clip bar: the bottom row grows to 400 with REC and folds back a bar after", "[ui][clip_bar]")
{
    ClipBarHeight h(BottomHeight::folded);
    CHECK(h.shown() == BottomHeight::folded);
    h.update(false, 10, 4);
    CHECK(h.shown() == BottomHeight::folded);
    h.update(true, 11, 4); // armed
    CHECK(h.shown() == BottomHeight::grown);
    CHECK(h.grown());
    h.update(true, 20, 4); // recording
    h.update(false, 24, 4); // the pass ended on a bar line
    CHECK(h.shown() == BottomHeight::grown);
    h.update(false, 27, 4);
    CHECK(h.shown() == BottomHeight::grown);
    h.update(false, 28, 4); // one bar later
    CHECK(h.shown() == BottomHeight::folded);
    // REC again before the fold keeps it open.
    h.update(true, 30, 4);
    h.update(false, 31, 4);
    h.update(true, 33, 4);
    h.update(false, 40, 4);
    CHECK(h.shown() == BottomHeight::grown);
    // The HEIGHT tile while grown: the next height from what shows, and
    // the growing ends.
    h.next();
    CHECK(h.shown() == BottomHeight::folded);
    CHECK_FALSE(h.grown());
    h.next();
    CHECK(h.shown() == BottomHeight::normal);
    h.next();
    CHECK(h.shown() == BottomHeight::grown);
    // Chosen 400: REC changes nothing.
    h.update(true, 50, 4);
    CHECK_FALSE(h.grown());
}

TEST_CASE("clip bar: clip notes sounding fold into the track's pitches", "[ui][clip_bar]")
{
    pun::ui::ViewState s;
    (void)pun::ui::fold_event(s, pun::engine::Event::make_clip_note({3, 1, 67, 100, true}));
    (void)pun::ui::fold_event(s, pun::engine::Event::make_clip_note({3, 1, 60, 100, true}));
    CHECK(s.tracks[1].clip_pitch_on(67));
    CHECK(s.tracks[1].clip_pitch_on(60));
    CHECK_FALSE(s.tracks[0].clip_pitch_on(67));
    const auto d = pun::ui::fold_event(s, pun::engine::Event::make_clip_note({3, 1, 67, 100, false}));
    CHECK((d & pun::ui::dirty_clip_bar) != 0);
    CHECK_FALSE(s.tracks[1].clip_pitch_on(67));
    CHECK(s.tracks[1].clip_pitch_on(60));
    (void)pun::ui::fold_event(s, pun::engine::Event::make_clip_step({3, pun::engine::ClipStepEvent::no_step, 16, 1, 0, false}));
    CHECK_FALSE(s.tracks[1].clip_pitch_on(60));
}

TEST_CASE("clip bar: NEW makes a clip of one bar of the set's meter: 3 beats in 3/4, 4 in 4/4 (ADR 0323)",
          "[ui][clip_bar][meter]")
{
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const Command& c) { return engine.push_command(c); });
    const auto four = model.new_clip();
    REQUIRE(four != pun::engine::no_clip);
    CHECK(engine.clip_store().get(four)->beats() == 4);
    REQUIRE(engine.push_command(Command::make_set_beats_per_bar(3)));
    const auto three = model.new_clip(); // the set's meter, before it lands on its bar line
    REQUIRE(three != pun::engine::no_clip);
    CHECK(engine.clip_store().get(three)->beats() == 3);
    CHECK(engine.clip_store().get(three)->length_ticks() == 3 * 960);
}

TEST_CASE("clip bar: the view model launches, edits, undoes, keeps, copies and records through the engine",
          "[ui][clip_bar]")
{
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const Command& c) { return engine.push_command(c); });
    double now = 0.0;
    const auto frame = [&](std::int64_t frames = 512) {
        render(engine, frames);
        now += 20.0;
        return model.update(now);
    };
    frame();
    CHECK(model.clip_bar().clip == pun::engine::no_clip);

    // NEW: an empty clip, launched on the selected track (shown at once).
    const auto first = model.new_clip();
    REQUIRE(first != pun::engine::no_clip);
    CHECK(model.clip_bar().clip == first);
    frame();
    CHECK(engine.current_track_clip(0).current() == first);
    CHECK(model.clip_bar().clip == first);
    CHECK(model.clip_bar().usage.tracks == std::vector<std::uint32_t>{0});

    // A RECENT CLIPS load: a clip of its own, launched in its place.
    ClipContents loaded;
    loaded.beats = 8;
    loaded.notes = {note(60, 0, 1), note(63, 4, 1)};
    const auto id = model.add_clip(loaded);
    REQUIRE(id != first);
    frame();
    REQUIRE(model.clip_bar().clip == id);
    REQUIRE(model.clip_bar().shown);
    CHECK(model.clip_bar().shown->notes().size() == 2);

    // Edits, undo, redo: one step each, on the set's stack (issue #459).
    auto& history = model.history();
    const auto steps = history.size();
    auto r = model.edit_clip(ClipEdit::toggle(67, 2));
    CHECK(r);
    CHECK(model.clip_bar().shown->notes().size() == 3);
    CHECK(history.size() == steps + 1);
    // A drag is one step.
    r = model.edit_clip(ClipEdit::length(67, 2, 2));
    r = model.edit_clip(ClipEdit::length(67, 2, 4), true);
    CHECK(history.size() == steps + 2);
    CHECK(pun::ui::note_start_step(model.clip_bar().shown->contents(), 67, 5) == std::optional<std::uint32_t>(2));
    CHECK(history.undo() == pun::ui::SetHistory::Outcome::done);
    CHECK(history.size() == steps + 1);
    CHECK(history.redo_size() == 1);
    CHECK_FALSE(pun::ui::note_start_step(model.clip_bar().shown->contents(), 67, 5));
    CHECK(history.redo() == pun::ui::SetHistory::Outcome::done);
    CHECK(history.size() == steps + 2);
    CHECK(pun::ui::note_start_step(model.clip_bar().shown->contents(), 67, 5) == std::optional<std::uint32_t>(2));
    // Contents (STEP, LENGTH, LAUNCH Q) as one edit.
    auto contents = model.clip_bar().shown->contents();
    contents.quantize = pun::engine::LaunchQuantize::beat;
    CHECK(model.edit_clip_contents(contents));
    CHECK(model.clip_bar().shown->quantize() == pun::engine::LaunchQuantize::beat);

    // Another track with no clip: no clip shown (ADR 0359).
    REQUIRE(model.select_track(1));
    frame();
    CHECK(model.state().selected == 1);
    CHECK(model.clip_bar().clip == pun::engine::no_clip);
    CHECK_FALSE(model.clip_bar().shown);
    CHECK_FALSE(model.launch_clip()); // nothing to launch
    // Launched here (as a scene would): now both tracks use it.
    CHECK(model.launch_clip_on(1, id));
    frame();
    CHECK(model.clip_bar().clip == id);
    CHECK(model.clip_bar().usage.tracks == std::vector<std::uint32_t>{0, 1});

    // An edit from track 1 of the shared clip makes a copy for it (0075);
    // track 0 keeps the original; the bar follows the copy.
    r = model.edit_clip(ClipEdit::toggle(72, 0));
    REQUIRE(r);
    CHECK(r.copied);
    CHECK(r.original == id);
    CHECK(r.kept_by == std::vector<std::uint32_t>{0});
    const auto copy = r.clip;
    CHECK(model.clip_bar().clip == copy);
    frame();
    CHECK(model.clip_bar().clip == copy);
    CHECK(engine.current_track_clip(0).current() == id);
    CHECK(model.clip_bar().usage.tracks == std::vector<std::uint32_t>{1});
    // Undo of the copy step: back to the shared clip (the copy goes once the
    // track lets go of it).
    REQUIRE(history.undo() == pun::ui::SetHistory::Outcome::done);
    CHECK(model.clip_bar().clip == id);
    frame();
    frame();
    frame();
    CHECK(engine.clip_store().get(copy) == nullptr);
    CHECK(model.clip_bar().clip == id);
    CHECK(model.clip_bar().usage.tracks == std::vector<std::uint32_t>{0, 1});

    // LINKED: the edit changes it for both.
    CHECK(model.set_clip_linked(true));
    CHECK(model.clip_bar().usage.linked);
    r = model.edit_clip(ClipEdit::toggle(72, 0));
    REQUIRE(r);
    CHECK_FALSE(r.copied);
    CHECK(r.clip == id);
    frame();
    CHECK(model.clip_bar().usage.linked);

    // Stop on track 1 (quantized; the transport is stopped, so at once).
    CHECK(model.stop_clip());
    frame();
    CHECK(engine.current_track_clip(1).current() == pun::engine::no_clip);
    // Stopped here: it stays shown while the track stays selected (ADR 0360)...
    CHECK(model.clip_bar().clip == id);
    // ...not once you come back to the track.
    REQUIRE(model.select_track(0));
    frame();
    CHECK(model.clip_bar().clip == id); // playing on track 0
    REQUIRE(model.select_track(1));
    frame();
    CHECK(model.clip_bar().clip == pun::engine::no_clip);
}

TEST_CASE("clip bar: a new track and a track with no clip show no clip; a launch waiting shows its clip (ADR 0359)",
          "[ui][clip_bar]")
{
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const Command& c) { return engine.push_command(c); });
    double now = 0.0;
    const auto frame = [&](std::int64_t frames = 512) {
        render(engine, frames);
        now += 20.0;
        return model.update(now);
    };
    frame();
    ClipContents contents;
    contents.beats = 4;
    contents.notes = {note(60, 0, 1)};
    const auto a = model.add_clip(contents);
    REQUIRE(a != pun::engine::no_clip);
    frame();
    REQUIRE(engine.current_track_clip(0).current() == a);
    REQUIRE(model.clip_bar().clip == a);

    SECTION("a track with no clip")
    {
        REQUIRE(model.select_track(2));
        CHECK((frame() & pun::ui::dirty_clip_bar) != 0);
        CHECK(model.clip_bar().track == 2);
        CHECK(model.clip_bar().clip == pun::engine::no_clip);
        CHECK_FALSE(model.clip_bar().shown);
        // Nothing to edit or launch.
        CHECK_FALSE(model.edit_clip(ClipEdit::toggle(64, 0)));
        CHECK_FALSE(model.launch_clip());
        CHECK(engine.current_track_clip(2).current() == pun::engine::no_clip);
        // Back on track 0: its clip.
        REQUIRE(model.select_track(0));
        frame();
        CHECK(model.clip_bar().clip == a);
    }
    SECTION("a new track")
    {
        REQUIRE(model.new_track(3));
        REQUIRE(model.select_track(3));
        frame();
        CHECK(model.clip_bar().clip == pun::engine::no_clip);
        CHECK_FALSE(model.clip_bar().shown);
        // NEW gives it a clip of its own, shown at once.
        const auto own = model.new_clip();
        REQUIRE(own != pun::engine::no_clip);
        CHECK(own != a);
        CHECK(model.clip_bar().clip == own);
    }
    SECTION("a launch waiting for the bar line shows its clip")
    {
        REQUIRE(model.set_tempo(120.0));
        REQUIRE(model.play());
        frame();
        REQUIRE(model.select_track(1));
        frame();
        REQUIRE(model.clip_bar().clip == pun::engine::no_clip);
        // The track takes it at the next bar line, not yet.
        REQUIRE(model.launch_clip_on(1, a));
        frame(64);
        const auto on_track = engine.current_track_clip(1);
        CHECK(on_track.playing == pun::engine::no_clip);
        CHECK(on_track.pending == a);
        CHECK(model.clip_bar().clip == a);
        CHECK(model.clip_bar().shown);
    }
}

TEST_CASE("clip bar: heard notes, + ADD LAST and REC through the view model", "[ui][clip_bar]")
{
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const Command& c) { return engine.push_command(c); });
    double now = 0.0;
    // As the app: the engine renders and the view model drains its events
    // (render_offline would drain them itself).
    std::vector<float> buffer(512);
    const auto run = [&](std::int64_t frames) {
        float* out = buffer.data();
        while (frames > 0) {
            const auto n = static_cast<std::uint32_t>(std::min<std::int64_t>(512, frames));
            engine.render(&out, 1, n);
            frames -= n;
            now += n / 48.0;
            (void)model.update(now);
        }
    };
    // 120 BPM: a beat is 24000 frames. The transport runs; notes are played
    // on beats 2 and 3 of bar 1, then the bar line passes.
    REQUIRE(engine.push_command(Command::make_transport(TransportAction::start)));
    run(24000);
    REQUIRE(engine.push_command(Command::make_note_on(60, 0.8f)));
    run(6000);
    REQUIRE(engine.push_command(Command::make_note_off(60)));
    run(18000);
    REQUIRE(engine.push_command(Command::make_note_on(64, 0.8f)));
    run(6000);
    REQUIRE(engine.push_command(Command::make_note_off(64)));
    run(24000 * 2 + 2048);
    // No clip yet: + ADD LAST would add the two notes (of a 2-bar clip).
    CHECK(model.clip_bar().clip == pun::engine::no_clip);
    REQUIRE(model.clip_bar().heard.size() == 2);
    CHECK(model.clip_bar().heard[0].pitch == 60);

    // + ADD LAST makes the clip and launches it on the track.
    const auto added = model.add_last();
    REQUIRE(added.clip != pun::engine::no_clip);
    CHECK(added.created);
    CHECK(added.added == 2);
    CHECK(model.clip_bar().clip == added.clip);
    run(512);
    CHECK(model.clip_bar().heard.empty()); // in the clip now
    run(24000 * 4);
    CHECK(engine.current_track_clip(0).current() == added.clip);
    CHECK(model.state().tracks[0].clip_playing);
    CHECK(model.state().tracks[0].clip == added.clip);

    // ● REC arms at the next bar line, then records.
    pun::engine::RecordOptions o;
    o.mode = pun::engine::RecordMode::replace;
    CHECK(model.press_rec(o));
    run(512);
    CHECK(model.clip_bar().rec.phase == pun::engine::RecPhase::armed);
    CHECK(model.state().tracks[0].rec_armed);
    CHECK(model.clip_bar().locked); // edits wait while REC goes into it
    CHECK(model.edit_clip(ClipEdit::toggle(70, 0)).status == pun::engine::ClipEditStatus::recording);
    run(24000 * 4);
    CHECK(model.clip_bar().rec.phase == pun::engine::RecPhase::recording);
    CHECK(model.state().tracks[0].recording);
    // REC again: stops at the next bar line; the pass finishes as one step.
    CHECK(model.press_rec(o));
    run(24000 * 4 + 512);
    CHECK(engine.last_record(0).pass == 1);
    CHECK(engine.last_record(0).started);
    CHECK(model.clip_bar().rec.phase == pun::engine::RecPhase::idle);
    CHECK_FALSE(model.clip_bar().locked);
    CHECK(model.state().cpu.dropped_events == 0);

    // Issue #459: the pass, one step of the set's UNDO when it landed; its
    // undo puts the clip back as it was before the pass.
    const auto pass = engine.last_record(0);
    REQUIRE(pass.changed);
    REQUIRE(pass.previous);
    const auto recorded = engine.clip_store().get(pass.clip);
    CHECK(model.history().undo_label() == "REC REPL " + recorded->name());
    REQUIRE(model.history().undo() == pun::ui::SetHistory::Outcome::done);
    CHECK(engine.clip_store().get(pass.clip)->contents() == pass.previous->contents());
    CHECK(model.history().undo_label().starts_with("+ ADD LAST"));
    REQUIRE(model.history().redo() == pun::ui::SetHistory::Outcome::done);
    CHECK(engine.clip_store().get(pass.clip)->contents() == recorded->contents());
    run(24000);
    CHECK(engine.current_track_clip(0).current() == added.clip); // nothing stopped
}

TEST_CASE("clip bar: STEP of 1/4, 1/2 and 1 BAR (pages, cells, the cycle, text)", "[ui][clip_bar]")
{
    // ADR 0152: after 1/8 in the cycle; 16 cells a page (4 / 8 / 16 bars).
    CHECK(pun::ui::next_step(StepLength::sixteenth) == StepLength::eighth);
    CHECK(pun::ui::next_step(StepLength::eighth) == StepLength::quarter);
    CHECK(pun::ui::next_step(StepLength::quarter) == StepLength::half);
    CHECK(pun::ui::next_step(StepLength::half) == StepLength::bar);
    CHECK(pun::ui::next_step(StepLength::bar) == StepLength::thirty_second);
    std::set<StepLength> seen;
    StepLength s = StepLength::sixteenth;
    for (std::size_t i = 0; i < pun::ui::step_cycle.size(); ++i) {
        seen.insert(s);
        s = pun::ui::next_step(s);
    }
    CHECK(s == StepLength::sixteenth);
    CHECK(seen.size() == 9);
    CHECK(pun::ui::step_name(StepLength::quarter) == "1/4");
    CHECK(pun::ui::step_name(StepLength::half) == "1/2");
    CHECK(pun::ui::step_name(StepLength::bar) == "1 BAR");

    for (const StepLength step : {StepLength::quarter, StepLength::half, StepLength::bar}) {
        CHECK(pun::ui::cells_per_page(step) == 16);
    }
    ClipContents c;
    c.beats = 64;
    c.step = StepLength::quarter;
    CHECK(pun::ui::page_count(c) == 4); // 4 bars a page
    CHECK(pun::ui::page_of_step(c.step, 17) == 1);
    c.step = StepLength::half;
    CHECK(pun::ui::page_count(c) == 2); // 8 bars a page
    c.step = StepLength::bar;
    CHECK(pun::ui::page_count(c) == 1); // 16 bars a page
    CHECK(pun::ui::page_of_step(c.step, 15) == 0);

    // Positions: bar.beat, no third number.
    CHECK(pun::ui::step_position(StepLength::quarter, 5) == "2.2");
    CHECK(pun::ui::step_position(StepLength::half, 3) == "2.3");
    CHECK(pun::ui::step_position(StepLength::bar, 2) == "3.1");
    CHECK(pun::ui::edit_label(ClipEdit::toggle(60, 2), StepLength::bar) == "TAP C3 3.1");
    CHECK(pun::ui::clip_info(c) == "16 BARS \xc2\xb7 1 BAR \xc2\xb7 0 NOTES");

    // A 1-bar clip at 1-bar steps is one cell; the rest of the page is past its end.
    ClipContents one;
    one.step = StepLength::bar;
    one.notes = {note(60, 2, 1)}; // a 1/16 note on beat 1's third sixteenth: off the bar grid
    one = pun::engine::normalize(one);
    const auto cells = pun::ui::row_cells(one, ClipRow{60}, 0, 16, {}, std::uint32_t{0}, true);
    CHECK(cells[0].kind == StepKind::start);
    CHECK_FALSE(cells[0].on_grid);
    CHECK(cells[0].playhead);
    CHECK(cells[1].kind == StepKind::past_end);
    CHECK(cells[15].kind == StepKind::past_end);
    CHECK(pun::ui::overview_lane(one) == std::vector<std::uint8_t>{100});

    // Quarter steps: a long note ties over its beats; the overview lane follows the step.
    ClipContents q;
    q.beats = 8;
    q.step = StepLength::quarter;
    q.notes = {ClipNote{62, 960, 2880, 90, false}};
    const auto qcells = pun::ui::row_cells(q, ClipRow{62}, 0, 16, {}, std::nullopt, false);
    CHECK(qcells[0].kind == StepKind::off);
    CHECK(qcells[1].kind == StepKind::start);
    CHECK(qcells[2].kind == StepKind::tie);
    CHECK(qcells[3].kind == StepKind::tie);
    CHECK(qcells[4].kind == StepKind::off);
    CHECK(qcells[8].kind == StepKind::past_end);
    const auto lane = pun::ui::overview_lane(q);
    REQUIRE(lane.size() == 8);
    CHECK(lane[1] == 90);
    CHECK(lane[3] == 1);

    // FOLLOW at 1/4: 16 bars are 64 steps, 7 views 8 steps (2 bars) apart.
    ClipBarUi ui;
    ui.clip_changed(5);
    c.step = StepLength::quarter;
    REQUIRE(pun::ui::view_count(c) == 7);
    ui.update_view(c, 50);
    CHECK(ui.view() == 6); // the last view: steps 48-63
    CHECK(ui.first_step(c.step) == 48);
    ui.view_by(1, pun::ui::view_count(c));
    CHECK(ui.view() == 0);
    CHECK_FALSE(ui.follow());
}

TEST_CASE("clip bar: the arrows move the view by half a page at every STEP length (ADR 0190)", "[ui][clip_bar]")
{
    // 16 cells a page and 8 a half page; 12 and 6 for triplets.
    for (const StepLength step : pun::ui::step_cycle) {
        const bool triplet = pun::engine::is_triplet(step);
        CHECK(pun::ui::half_page(step) == (triplet ? 6u : 8u));
        CHECK(pun::ui::view_first_step(step, 3) == (triplet ? 18u : 24u));
        ClipContents c;
        c.beats = 64;
        c.step = step;
        const std::uint32_t steps = pun::engine::step_count(c);
        const auto cells = static_cast<std::uint32_t>(pun::ui::cells_per_page(step));
        const std::uint32_t views = pun::ui::view_count(c);
        CAPTURE(pun::ui::step_name(step), steps, views);
        // The last view is the first to reach the clip's end, on a half page.
        const std::uint32_t last_first = pun::ui::view_first_step(step, views - 1);
        CHECK(last_first + cells >= steps);
        if (views > 1) {
            CHECK(pun::ui::view_first_step(step, views - 2) + cells < steps);
        }
        // ▶ steps through every view, half a page each, and wraps.
        ClipBarUi ui;
        ui.clip_changed(1);
        std::uint32_t before = ui.first_step(step);
        for (std::uint32_t v = 1; v < views; ++v) {
            ui.view_by(1, views);
            CHECK(ui.first_step(step) == before + pun::ui::half_page(step));
            before = ui.first_step(step);
        }
        ui.view_by(1, views);
        CHECK(ui.view() == 0);
        ui.view_by(-1, views);
        CHECK(ui.view() == views - 1);
    }
    // At 1/16: 1 bar is one view; 2 bars three (1.1, 1.3, 2.1); 16 bars 31.
    ClipContents c;
    c.beats = 4;
    CHECK(pun::ui::view_count(c) == 1);
    c.beats = 8;
    CHECK(pun::ui::view_count(c) == 3);
    c.beats = 64;
    CHECK(pun::ui::view_count(c) == 31);
    // 1/4: 4 bars a page, 2 a half page; 1 BAR: 16 bars fit one view.
    c.step = StepLength::quarter;
    CHECK(pun::ui::view_count(c) == 7);
    c.step = StepLength::half;
    CHECK(pun::ui::view_count(c) == 3);
    c.step = StepLength::bar;
    CHECK(pun::ui::view_count(c) == 1);
    // Triplets: 1/8T is 12 steps a bar: a page a bar, a half page half a bar.
    c.step = StepLength::eighth_triplet;
    c.beats = 8;
    CHECK(pun::ui::view_count(c) == 3);
    CHECK(pun::ui::view_of_step(c, 7) == 1);
    CHECK(pun::ui::view_of_step(c, 23) == 2); // the last view at most
    c.step = StepLength::sixteenth_triplet; // 24 a bar: a page is half a bar
    CHECK(pun::ui::view_count(c) == 7);

    // The readout: the bars in view, first step to last.
    ClipContents r;
    r.beats = 16;
    CHECK(pun::ui::view_bars(r, 0) == "BARS 1.1\xe2\x80\x93" "1.4");
    CHECK(pun::ui::view_bars(r, 1) == "BARS 1.3\xe2\x80\x93" "2.2");
    CHECK(pun::ui::view_bars(r, 6) == "BARS 4.1\xe2\x80\x93" "4.4");
    r.step = StepLength::quarter;
    CHECK(pun::ui::view_bars(r, 0) == "BARS 1.1\xe2\x80\x93" "4.4");
    r.step = StepLength::eighth_triplet;
    CHECK(pun::ui::view_bars(r, 1) == "BARS 1.3\xe2\x80\x93" "2.2");
    r.step = StepLength::thirty_second; // 16 steps: half a bar
    CHECK(pun::ui::view_bars(r, 1) == "BARS 1.2\xe2\x80\x93" "1.3");
    r.step = StepLength::bar;
    r.beats = 4;
    CHECK(pun::ui::view_bars(r, 0) == "BAR 1.1");
    r.beats = 16;
    CHECK(pun::ui::view_bars(r, 0) == "BARS 1.1\xe2\x80\x93" "4.1"); // within the clip
}

TEST_CASE("clip bar in 3/4: lengths, fractions, LENGTH, bar.beat and the bar lines (ADR 0323)", "[ui][clip_bar]")
{
    using pun::ui::length_text;
    // Whole bars, and fractions written out (OCR A has no ⅓ or ¾).
    CHECK(length_text(6, 3) == "2 BARS");
    CHECK(length_text(3, 3) == "1 BAR");
    CHECK(length_text(4, 3) == "1 1/3 BARS");
    CHECK(length_text(5, 3) == "1 2/3 BARS");
    CHECK(length_text(2, 3) == "2/3 BAR");
    CHECK(length_text(16, 3) == "5 1/3 BARS");
    // 4/4 unchanged; a 3/4 clip in 4/4 is ¾ of a bar.
    CHECK(length_text(8, 4) == "2 BARS");
    CHECK(length_text(4, 4) == "1 BAR");
    CHECK(length_text(3, 4) == "3/4 BAR");
    CHECK(length_text(6, 4) == "1 1/2 BARS");
    CHECK(length_text(9, 4) == "2 1/4 BARS");

    ClipContents c;
    c.beats = 4; // a 4/4 bar kept in 3/4
    c.notes = {note(60, 0, 1)};
    CHECK(pun::ui::clip_info(c, 3) == "1 1/3 BARS \xc2\xb7 1/16 \xc2\xb7 1 NOTE");
    CHECK(pun::ui::clip_info(c, 4) == "1 BAR \xc2\xb7 1/16 \xc2\xb7 1 NOTE");
    CHECK(pun::ui::clip_bars(c, 3) == 2); // a part bar rounded up
    CHECK(pun::ui::clip_bars(c, 4) == 1);

    // LENGTH: 1, 2, 4, 8, 16 bars of the meter, in beats; a part bar goes to
    // the next whole length.
    CHECK(pun::ui::next_length(3, 3) == 6);
    CHECK(pun::ui::next_length(4, 3) == 6);   // 1 1/3 -> 2 bars
    CHECK(pun::ui::next_length(6, 3) == 12);
    CHECK(pun::ui::next_length(48, 3) == 3);  // 16 bars -> 1
    CHECK(pun::ui::next_length(50, 3) == 3);
    CHECK(pun::ui::next_length(4, 4) == 8);   // 4/4 as before
    CHECK(pun::ui::next_length(3, 4) == 4);   // a 3/4 bar in 4/4 -> 1 bar

    // bar.beat in bars of 3 beats.
    CHECK(pun::ui::step_position(StepLength::sixteenth, 12, 3) == "2.1.1");
    CHECK(pun::ui::step_position(StepLength::sixteenth, 22, 3) == "2.3.3");
    CHECK(pun::ui::step_position(StepLength::quarter, 5, 3) == "2.3");
    CHECK(pun::ui::step_position(StepLength::quarter, 5, 4) == "2.2");
    CHECK(pun::ui::step_position(StepLength::half, 3, 3) == "3.1"); // beat 7
    CHECK(pun::ui::edit_label(ClipEdit::toggle(67, 13), StepLength::sixteenth, 3) == "TAP G3 2.1.2");
    ClipContents r;
    r.beats = 12; // 4 bars of 3/4, 48 steps: views of 8 apart
    CHECK(pun::ui::view_bars(r, 0, 3) == "BARS 1.1\xe2\x80\x93" "2.1");
    CHECK(pun::ui::view_bars(r, 1, 3) == "BARS 1.3\xe2\x80\x93" "2.3");
    CHECK(pun::ui::view_bars(r, 0, 4) == "BARS 1.1\xe2\x80\x93" "1.4");

    // The bar lines: every 12 sixteenths in 3/4, every 16 in 4/4.
    CHECK(pun::ui::step_ends_bar(StepLength::sixteenth, 11, 3));
    CHECK(pun::ui::step_ends_bar(StepLength::sixteenth, 23, 3));
    CHECK_FALSE(pun::ui::step_ends_bar(StepLength::sixteenth, 15, 3));
    CHECK(pun::ui::step_ends_bar(StepLength::sixteenth, 15, 4));
    CHECK_FALSE(pun::ui::step_ends_bar(StepLength::sixteenth, 11, 4));
    CHECK(pun::ui::step_ends_bar(StepLength::quarter, 2, 3));
    CHECK(pun::ui::step_ends_bar(StepLength::eighth_triplet, 8, 3)); // 9 a bar of 3/4
    // A 1/2 step across a 3/4 bar line (beats 2-4) is the one it falls in.
    CHECK_FALSE(pun::ui::step_ends_bar(StepLength::half, 0, 3));
    CHECK(pun::ui::step_ends_bar(StepLength::half, 1, 3));
    CHECK(pun::ui::step_ends_bar(StepLength::half, 2, 3)); // beats 4-6 end bar 2
}

TEST_CASE("clip bar: FOLLOW keeps the view while the playhead is in it (ADR 0190)", "[ui][clip_bar]")
{
    ClipContents c;
    c.beats = 16; // 64 steps, views 8 apart
    ClipBarUi ui;
    ui.clip_changed(1);
    ui.toggle_follow();
    ui.view_by(1, pun::ui::view_count(c)); // steps 8-23
    ui.toggle_follow();
    REQUIRE(ui.follow());
    for (std::uint32_t s = 8; s < 24; ++s) {
        ui.update_view(c, s);
        CHECK(ui.view() == 1); // in view: it stays, at the half page
    }
    ui.update_view(c, 24); // left: the next view starts at the playhead
    CHECK(ui.first_step(c.step) == 24);
    for (std::uint32_t s = 25; s < 40; ++s) {
        ui.update_view(c, s);
    }
    CHECK(ui.first_step(c.step) == 24);
    ui.update_view(c, 40);
    CHECK(ui.first_step(c.step) == 40);
    ui.update_view(c, 56); // the last view (48-63) holds it
    CHECK(ui.first_step(c.step) == 48);
    ui.update_view(c, 63);
    CHECK(ui.first_step(c.step) == 48);
    ui.update_view(c, 0); // round to the start
    CHECK(ui.view() == 0);
    ui.update_view(c, std::nullopt); // stopped: stays
    CHECK(ui.view() == 0);
    // A shorter clip: the view comes back within it.
    ui.toggle_follow();
    ui.view_by(-1, pun::ui::view_count(c)); // the last
    c.beats = 4;
    ui.update_view(c, std::nullopt);
    CHECK(ui.view() == 0);
    // Triplets: 1/8T, 2 bars (24 steps), views 6 apart.
    ClipContents t;
    t.beats = 8;
    t.step = StepLength::eighth_triplet;
    ClipBarUi tu;
    tu.clip_changed(2);
    tu.update_view(t, 11);
    CHECK(tu.view() == 0);
    tu.update_view(t, 12);
    CHECK(tu.first_step(t.step) == 12);
}

TEST_CASE("clip bar: 0153's open edges at the view's edges, on half pages (ADR 0190)", "[ui][clip_bar]")
{
    // A note over steps 4-11 and one over 14-21 (2 bars at 1/16).
    ClipContents c;
    c.beats = 8;
    c.notes = {note(60, 4, 8), note(60, 14, 8)};
    c = pun::engine::normalize(c);
    // View 1 (steps 8-23): the first note goes on from before (no left edge,
    // no start mark), the second is whole.
    const auto v1 = pun::ui::row_cells(c, ClipRow{60}, 8, 16, {}, std::nullopt, false);
    CHECK(v1[0].kind == StepKind::tie);
    CHECK(v1[0].open_left);
    CHECK(v1[0].run == RunPlace::middle);
    CHECK(v1[3].run == RunPlace::end);
    CHECK(v1[6].kind == StepKind::start);
    CHECK(v1[6].run == RunPlace::start);
    CHECK_FALSE(v1[6].open_left);
    CHECK(v1[13].run == RunPlace::end);
    CHECK_FALSE(v1[13].open_right);
    CHECK_FALSE(v1[15].open_right);
    // View 0 (0-15): the second note runs on to the next view (no right edge).
    const auto v0 = pun::ui::row_cells(c, ClipRow{60}, 0, 16, {}, std::nullopt, false);
    CHECK(v0[4].run == RunPlace::start);
    CHECK(v0[11].run == RunPlace::end);
    CHECK(v0[15].open_right);
    CHECK(v0[15].run == RunPlace::middle);
    // View 2 (16-31): the second note's tail, open left.
    const auto v2 = pun::ui::row_cells(c, ClipRow{60}, 16, 16, {}, std::nullopt, false);
    CHECK(v2[0].open_left);
    CHECK(v2[5].run == RunPlace::end);
    CHECK_FALSE(v2[6].open_left);
    // Triplets: a half page of 6.
    ClipContents t;
    t.beats = 8;
    t.step = StepLength::eighth_triplet;
    t.notes = {ClipNote{62, 4 * 320, 4 * 320, 100, false}}; // steps 4-7 (320 ticks a step)
    t = pun::engine::normalize(t);
    const auto t1 = pun::ui::row_cells(t, ClipRow{62}, 6, 12, {}, std::nullopt, false);
    CHECK(t1[0].open_left);
    CHECK(t1[1].run == RunPlace::end);
    const auto t0 = pun::ui::row_cells(t, ClipRow{62}, 0, 12, {}, std::nullopt, false);
    CHECK(t0[4].run == RunPlace::start);
    CHECK_FALSE(t0[11].open_right);
}

TEST_CASE("clip bar: a length drag held at the grid's edge moves the view on (ADR 0190)", "[ui][clip_bar]")
{
    // The hold: 400 ms at an edge, then again every 400 ms; leaving resets it.
    pun::ui::EdgeHold hold;
    CHECK(hold.update(1, 0.0) == 0);
    CHECK(hold.update(1, 399.0) == 0);
    CHECK(hold.update(1, 400.0) == 1);
    CHECK(hold.update(1, 700.0) == 0);
    CHECK(hold.update(1, 800.0) == 1);
    CHECK(hold.update(0, 900.0) == 0);
    CHECK(hold.update(1, 1000.0) == 0);
    CHECK(hold.update(1, 1300.0) == 0);
    CHECK(hold.update(-1, 1400.0) == 0); // another edge starts over
    CHECK(hold.update(-1, 1800.0) == -1);
    hold.reset();
    CHECK(hold.update(-1, 1900.0) == 0);

    // A drag across two views: a note at step 4, 1 step, grabbed there; the
    // pointer held at the last column (15) of a 4-bar clip at 1/16.
    ClipContents c;
    c.beats = 16;
    const std::uint32_t steps = pun::engine::step_count(c);
    pun::ui::CellDrag d;
    d.start_step = 4;
    d.grab_step = 4;
    d.first_length = 1;
    ClipBarUi ui;
    ui.clip_changed(1);
    const auto length_now = [&] { return d.length_at(ui.first_step(c.step) + 15, steps); };
    CHECK(length_now() == 12); // steps 4-15
    const std::uint32_t views = pun::ui::view_count(c);
    double now = 0.0;
    hold.update(1, now);
    std::vector<std::uint32_t> lengths;
    for (int frame = 0; frame < 200; ++frame) { // 4 s of frames
        now += 20.0;
        const int edge = ui.view() + 1 < views ? 1 : 0;
        if (const int move = hold.update(edge, now); move != 0 && ui.move_view(move, views)) {
            lengths.push_back(length_now());
        }
    }
    // Half a page each 400 ms, through two views and on, up to the clip's end.
    REQUIRE(lengths.size() == 6);
    CHECK(lengths[0] == 20);
    CHECK(lengths[1] == 28);
    CHECK(lengths.back() == 60); // steps 4-63: the clip's end
    CHECK_FALSE(ui.follow());
    CHECK_FALSE(ui.move_view(1, views)); // the last view: no further
    CHECK(d.length_at(1000, steps) == 60);
    // Back: dragged left of the start, at least a step.
    CHECK(d.length_at(0, steps) == 1);
}

TEST_CASE("clip bar: a velocity drag shows VEL and its value, placed by its cell, gone at the end (ADR 0365)",
          "[ui][clip_bar]")
{
    using pun::ui::CellDrag;
    namespace cb = pun::ui::clip_bar;
    // The text and the value, up and down, clamped at 1 and 127.
    CellDrag d;
    d.first_velocity = 100;
    CHECK_FALSE(d.tag_velocity()); // no drag yet
    CHECK(d.decide(0.0f, -9.0f) == CellDrag::Axis::velocity);
    CHECK_FALSE(d.tag_velocity()); // decided, not moved: nothing written yet
    CHECK(d.move_velocity(-30.0f) == 125);
    REQUIRE(d.tag_velocity());
    CHECK(*d.tag_velocity() == 125);
    CHECK(pun::ui::velocity_tag_text(*d.tag_velocity()) == "VEL 125");
    CHECK(d.move_velocity(30.0f) == 75); // down: softer
    CHECK(*d.tag_velocity() == 75);
    CHECK(d.move_velocity(-400.0f) == 127);
    CHECK(pun::ui::velocity_tag_text(*d.tag_velocity()) == "VEL 127");
    CHECK(d.move_velocity(400.0f) == 1);
    CHECK(pun::ui::velocity_tag_text(*d.tag_velocity()) == "VEL 1");
    CHECK(pun::ui::velocity_tag_text(0) == "VEL 1");
    CHECK(pun::ui::velocity_tag_text(200) == "VEL 127");
    // Gone at the end of the drag.
    d.end();
    CHECK_FALSE(d.tag_velocity());
    CHECK(d.axis == CellDrag::Axis::none);
    // A length drag shows none.
    CellDrag l;
    l.first_velocity = 100;
    CHECK(l.decide(9.0f, 0.0f) == CellDrag::Axis::length);
    CHECK_FALSE(l.tag_velocity());
    // A lane drag is velocity from the press (the component sets the axis).
    CellDrag lane;
    lane.first_velocity = 64;
    lane.axis = CellDrag::Axis::velocity;
    CHECK_FALSE(lane.tag_velocity());
    (void)lane.move_velocity(-15.0f);
    CHECK(lane.tag_velocity() == std::optional<std::uint8_t>{77});

    CHECK(cb::tag_text_px >= 14.0f); // stage-readable
    // Placement at 1280 and 1920, 220 and 400 (with the lane).
    for (const int width : {1280 - 184, 1920 - 184}) {
        for (const BottomHeight h : {BottomHeight::normal, BottomHeight::grown}) {
            CAPTURE(width, static_cast<int>(h));
            const auto layout = pun::ui::layout_clip_bar(width, h);
            REQUIRE(layout.rows >= 3);
            const auto in_room = [&](const pun::ui::Rect& r) {
                return r.x >= layout.grid.x && r.right() <= layout.grid.right() && r.y >= layout.row_y &&
                       r.bottom() <= layout.grid.bottom() && inside(r, width, static_cast<int>(h));
            };
            // A cell mid-grid: centred just above it, the tag's text.
            const auto mid = layout.cell(1, 7);
            const auto t = pun::ui::velocity_tag(layout, mid, 96);
            CHECK(t.text == "VEL 96");
            CHECK(t.box.w == cb::tag_w);
            CHECK(t.box.h == cb::tag_h);
            CHECK(t.box.bottom() == mid.y - cb::tag_gap);
            CHECK(t.box.x + t.box.w / 2 == mid.x + mid.w / 2);
            CHECK(in_room(t.box));
            // The top row: no room above (the header and ruler aren't the
            // rows), so below the cell.
            for (const std::size_t i : {std::size_t{0}, std::size_t{7}, layout.cells - 1}) {
                const auto top = layout.cell(0, i);
                const auto tt = pun::ui::velocity_tag(layout, top, 64);
                CHECK(tt.box.y == top.bottom() + cb::tag_gap);
                CHECK_FALSE(overlaps(tt.box, top));
                CHECK(in_room(tt.box));
            }
            // The edges: the first and the last column stay inside the grid.
            const auto first = pun::ui::velocity_tag(layout, layout.cell(2, 0), 1);
            CHECK(first.box.x >= layout.grid.x);
            CHECK(in_room(first.box));
            const auto last_cell = layout.cell(2, layout.cells - 1);
            const auto last = pun::ui::velocity_tag(layout, last_cell, 127);
            CHECK(in_room(last.box));
            CHECK(last.box.right() <= layout.grid.right());
            CHECK(last.box.bottom() == last_cell.y - cb::tag_gap);
            // A cell at the bar's very edge (not one the layout makes): kept in.
            const auto edge = pun::ui::velocity_tag(layout, {layout.grid.right() - 10, layout.row_y + 100, 10, 46}, 5);
            CHECK(edge.box.right() == layout.grid.right());
            const auto edge_l = pun::ui::velocity_tag(layout, {layout.grid.x, layout.row_y + 100, 10, 46}, 5);
            CHECK(edge_l.box.x == layout.grid.x);
            // The lane at 400: above its cell (over the last row), inside.
            if (h == BottomHeight::grown) {
                REQUIRE_FALSE(layout.lane.empty());
                for (const std::size_t i : {std::size_t{0}, std::size_t{5}, layout.cells - 1}) {
                    const auto lc = layout.lane_cell(i);
                    const auto lt = pun::ui::velocity_tag(layout, lc, 100);
                    CHECK(lt.box.bottom() == lc.y - cb::tag_gap);
                    CHECK(in_room(lt.box));
                }
            }
        }
    }
}

TEST_CASE("clip bar: a row's label held arms CLEAR ROW?, a tap on it clears the row (ADR 0404)", "[ui][clip_bar]")
{
    using Tap = ClipBarUi::LabelTap;
    ClipBarUi ui;
    ui.clip_changed(5);
    CHECK(ClipBarUi::row_hold_ms == 400.0);

    // A short press is a plain tap (the lane shows the row); nothing arms.
    ui.label_down(67, false, 0.0);
    CHECK(ui.row_holding());
    ui.update(399.0);
    CHECK_FALSE(ui.row_clear_armed());
    CHECK(ui.label_up(true) == Tap::touch);
    CHECK_FALSE(ui.row_holding());

    // Held 400 ms: armed; the release of that press does nothing more.
    ui.label_down(67, false, 1000.0);
    ui.update(1400.0);
    CHECK(ui.row_clear_armed() == std::optional<std::uint8_t>(67));
    CHECK(ui.label_up(true) == Tap::none);
    CHECK(ui.row_clear_armed() == std::optional<std::uint8_t>(67));
    // The next tap on it clears, and disarms; a long press on it no longer re-times.
    ui.label_down(67, false, 2000.0);
    CHECK_FALSE(ui.row_holding());
    ui.update(3000.0);
    CHECK(ui.label_up(true) == Tap::clear);
    CHECK_FALSE(ui.row_clear_armed());

    // A press that moves (a drag) arms nothing.
    ui.label_down(63, false, 4000.0);
    ui.label_moved();
    ui.update(5000.0);
    CHECK_FALSE(ui.row_clear_armed());
    CHECK(ui.label_up(false) == Tap::none);

    // + ROW has no hold.
    ui.label_down(60, true, 6000.0);
    ui.update(7000.0);
    CHECK_FALSE(ui.row_clear_armed());
    CHECK(ui.label_up(true) == Tap::touch);

    // A press on another row's label disarms (and times its own hold).
    const auto arm = [&](std::uint8_t pitch, double at) {
        ui.label_down(pitch, false, at);
        ui.update(at + ClipBarUi::row_hold_ms);
        (void)ui.label_up(true);
    };
    arm(67, 8000.0);
    ui.label_down(63, false, 9000.0);
    CHECK_FALSE(ui.row_clear_armed());
    CHECK(ui.label_up(true) == Tap::touch);
    arm(67, 10000.0);
    ui.label_down(60, true, 11000.0); // + ROW
    CHECK_FALSE(ui.row_clear_armed());
    (void)ui.label_up(true);
    // A press elsewhere or Esc (disarm_row), another clip, another set.
    arm(67, 12000.0);
    ui.disarm_row();
    CHECK_FALSE(ui.row_clear_armed());
    arm(67, 13000.0);
    ui.continue_with(6); // the same clip under a new id: stays armed
    CHECK(ui.row_clear_armed());
    ui.clip_changed(7);
    CHECK_FALSE(ui.row_clear_armed());
    arm(67, 14000.0);
    ui.forget_set();
    CHECK_FALSE(ui.row_clear_armed());
    // It doesn't time out by itself (CLEAR ALL's 4 s is CLEAR ALL's).
    arm(67, 15000.0);
    ui.update(60000.0);
    CHECK(ui.row_clear_armed());

    // The edit: the row's notes and the row go; one undo step, "CLEAR ROW G3".
    CHECK(pun::ui::edit_label(ClipEdit::row_clear(67), StepLength::sixteenth) == "CLEAR ROW G3");
    ClipContents c;
    c.beats = 4;
    c.notes = {note(60, 0, 1), note(67, 4, 2), note(67, 8, 1)};
    c.rows = {72};
    c = pun::engine::normalize(c);
    const auto cleared = pun::engine::apply_edit(c, ClipEdit::row_clear(67));
    CHECK(cleared.notes.size() == 1);
    const auto used = pun::ui::clip_rows(cleared, RowsMode::used, 60, {});
    CHECK(std::none_of(used.begin(), used.end(), [](const ClipRow& r) { return r.pitch == 67; }));
    // An added row (+ ROW) clears too.
    const auto no_added = pun::ui::clip_rows(pun::engine::apply_edit(cleared, ClipEdit::row_clear(72)), RowsMode::used, 60, {});
    CHECK(std::none_of(no_added.begin(), no_added.end(), [](const ClipRow& r) { return r.pitch == 72; }));
    // SCALE and KEYS keep showing the row, empty.
    for (const auto mode : {RowsMode::scale, RowsMode::keys}) {
        const auto rows = pun::ui::clip_rows(cleared, mode, 60, {});
        const auto it = std::find_if(rows.begin(), rows.end(), [](const ClipRow& r) { return r.pitch == 67; });
        REQUIRE(it != rows.end());
        const auto cells = pun::ui::row_cells(cleared, *it, 0, 16, {}, std::nullopt, false);
        CHECK(std::all_of(cells.begin(), cells.end(), [](const StepLook& s) { return s.kind == StepKind::off; }));
    }
}

TEST_CASE("clip bar: CLEAR ROW through the view model is one undo step", "[ui][clip_bar]")
{
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const Command& c) { return engine.push_command(c); });
    double now = 0.0;
    const auto frame = [&] {
        render(engine, 512);
        now += 20.0;
        return model.update(now);
    };
    frame();
    ClipContents loaded;
    loaded.beats = 4;
    loaded.notes = {note(60, 0, 1), note(63, 4, 1), note(63, 8, 1)};
    const auto id = model.add_clip(loaded);
    REQUIRE(id != pun::engine::no_clip);
    frame();
    REQUIRE(model.clip_bar().shown);
    const auto undo_before = model.history().size();
    CHECK(model.edit_clip(ClipEdit::row_clear(63), false, "CLEAR ROW G3"));
    CHECK(model.clip_bar().shown->notes().size() == 1);
    CHECK(model.history().size() == undo_before + 1);
    CHECK(model.history().undo_label().starts_with("CLEAR ROW G3 "));
    CHECK(model.history().undo() == pun::ui::SetHistory::Outcome::done);
    CHECK(model.clip_bar().shown->notes().size() == 3);
}

TEST_CASE("clip bar: + ADD LAST held opens its length picker, a tap picks (ADR 0404)", "[ui][clip_bar]")
{
    using Tap = ClipBarUi::AddLastTap;
    ClipBarUi ui;
    CHECK(ClipBarUi::add_last_hold_ms == 400.0);

    // A short press is a plain tap: + ADD LAST, as before.
    ui.add_last_down(0.0);
    CHECK(ui.add_last_holding());
    ui.update(399.0);
    CHECK_FALSE(ui.add_last_picker_open());
    CHECK(ui.add_last_up(true) == Tap::add);
    CHECK_FALSE(ui.add_last_holding());
    // A drag adds nothing and opens nothing.
    ui.add_last_down(1000.0);
    ui.add_last_moved();
    ui.update(2000.0);
    CHECK_FALSE(ui.add_last_picker_open());
    CHECK(ui.add_last_up(false) == Tap::none);

    // Held 400 ms: open; the release of that press adds nothing.
    ui.add_last_down(3000.0);
    ui.update(3400.0);
    CHECK(ui.add_last_picker_open());
    CHECK(ui.add_last_up(true) == Tap::none);
    CHECK(ui.add_last_picker_open());
    // Released on the picker by the press that opened it: no pick.
    ui.close_add_last_picker();
    ui.add_last_down(4000.0);
    ui.update(4400.0);
    CHECK_FALSE(ui.add_last_pick(true, 8u));
    CHECK(ui.add_last_picker_open());
    // A tap on a length picks it and closes the picker.
    CHECK(ui.add_last_pick(true, 4u) == std::optional<std::uint32_t>(4u));
    CHECK_FALSE(ui.add_last_picker_open());
    // Closed: a release on where the picker was picks nothing.
    CHECK_FALSE(ui.add_last_pick(true, 4u));

    // A drag on the picker, or a release off a length, keeps it open.
    ui.add_last_down(5000.0);
    ui.update(5400.0);
    (void)ui.add_last_up(true);
    CHECK_FALSE(ui.add_last_pick(false, 1u));
    CHECK_FALSE(ui.add_last_pick(true, std::nullopt));
    CHECK(ui.add_last_picker_open());
    // A press elsewhere or Esc (close_add_last_picker), another set.
    ui.close_add_last_picker();
    CHECK_FALSE(ui.add_last_picker_open());
    ui.add_last_down(6000.0);
    ui.update(6400.0);
    (void)ui.add_last_up(true);
    ui.forget_set();
    CHECK_FALSE(ui.add_last_picker_open());
    // It doesn't close by itself.
    ui.add_last_down(7000.0);
    ui.update(7400.0);
    (void)ui.add_last_up(true);
    ui.update(60000.0);
    CHECK(ui.add_last_picker_open());
}

TEST_CASE("clip bar: + ADD LAST's length picker: 1, 2, 4, 8 over REC and + ADD LAST; NEW n BARS (ADR 0404)",
          "[ui][clip_bar]")
{
    using pun::ui::add_last_length_at;
    using pun::ui::add_last_length_cell;
    for (const auto height : {BottomHeight::folded, BottomHeight::normal, BottomHeight::grown}) {
        for (const int width : {1280, 1920, 2560}) {
            const auto l = pun::ui::layout_clip_bar(width, height);
            const auto& a = l.add_last_len;
            CAPTURE(width, static_cast<int>(height));
            // Over the tile and REC beside it.
            CHECK(a.x == l.rec.x);
            CHECK(a.right() == l.add_last.right());
            CHECK(a.y == l.add_last.y);
            CHECK(a.h == l.add_last.h);
            int last_right = a.x - pun::ui::clip_bar::tile_gap;
            for (std::size_t i = 0; i < 4; ++i) {
                const auto c = add_last_length_cell(a, i);
                CHECK(c.x == last_right + pun::ui::clip_bar::tile_gap);
                CHECK(c.w >= 48); // big enough to hit on stage
                last_right = c.right();
                CHECK(add_last_length_at(a, c.x + c.w / 2, c.y + c.h / 2) == pun::engine::add_last_lengths[i]);
            }
            CHECK(last_right == a.right());
            CHECK_FALSE(add_last_length_at(a, a.x - 1, a.y + 1));
            CHECK_FALSE(add_last_length_at(a, a.x + 1, a.bottom()));
            const auto gap = add_last_length_cell(a, 0).right(); // between 1 and 2
            CHECK_FALSE(add_last_length_at(a, gap, a.y + 1));
        }
    }

    // The tile's small line: with no clip, the new clip's length.
    using pun::ui::add_last_line;
    CHECK(add_last_line(false, 2, 0) == "NEW 2 BARS");
    CHECK(add_last_line(false, 1, 0) == "NEW 1 BAR");
    CHECK(add_last_line(false, 8, 3) == "NEW 8 BARS \xc2\xb7 3 HEARD");
    CHECK(add_last_line(true, 8, 0) == "PLAY SOMETHING FIRST");
    CHECK(add_last_line(true, 8, 1) == "1 NOTE HEARD");
    CHECK(add_last_line(true, 2, 5) == "5 NOTES HEARD");

    CHECK(pun::ui::parse_clip_bar_demo("addlastlen")->add_last_len);
    CHECK_FALSE(pun::ui::parse_clip_bar_demo("clearrow")->add_last_len);
}

TEST_CASE("clip bar: + ADD LAST makes a new clip of the set's length (ADR 0404)", "[ui][clip_bar]")
{
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const Command& c) { return engine.push_command(c); });
    double now = 0.0;
    std::vector<float> buffer(512);
    const auto run = [&](std::int64_t frames) {
        float* out = buffer.data();
        while (frames > 0) {
            const auto n = static_cast<std::uint32_t>(std::min<std::int64_t>(512, frames));
            engine.render(&out, 1, n);
            frames -= n;
            now += n / 48.0;
            (void)model.update(now);
        }
    };
    CHECK(model.add_last_bars() == 2);
    const auto rev = engine.set_revision();
    model.set_add_last_bars(4); // the picker's tap
    CHECK(engine.add_last_bars() == 4);
    CHECK(engine.set_revision() != rev); // the set changed
    CHECK(engine.capture_set().transport.add_last_bars == 4);

    // 120 BPM: a beat is 24000 frames. A note on beat 2, then the bar line.
    REQUIRE(engine.push_command(Command::make_transport(TransportAction::start)));
    run(24000);
    REQUIRE(engine.push_command(Command::make_note_on(60, 0.8f)));
    run(6000);
    REQUIRE(engine.push_command(Command::make_note_off(60)));
    run(24000 * 3 + 2048);
    CHECK(model.clip_bar().on_track.current() == pun::engine::no_clip);
    const auto added = model.add_last();
    REQUIRE(added.clip != pun::engine::no_clip);
    CHECK(added.created);
    const auto clip = engine.clip_store().get(added.clip);
    REQUIRE(clip != nullptr);
    CHECK(clip->beats() == 16); // 4 bars of 4/4
}
