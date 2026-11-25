// The CLIP BAR (issue #85, ADR 0056): its layout at 64 / 220 / 400 at the
// 1280 and 1920 widths (16 cells of at least 44 px, 3 / 5 / 6 rows), its
// rows (USED with heard pitches and + ROW, SCALE, KEYS), the cells (start,
// tie, heard, past the end, playhead, sounding), the drag's axis, the text,
// the bar's own state (pages and FOLLOW, the two-step CLEAR ALL, the undo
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
            for (const auto& r : {l.name, l.share, l.launch_q, l.new_clip, l.keep, l.recent, l.rec, l.add_last, l.mode,
                                  l.input_q, l.undo, l.redo}) {
                CHECK(inside(r, width, 220));
                CHECK(r.w >= pun::ui::min_target_px);
                CHECK(r.h >= pun::ui::min_target_px);
            }
            CHECK_FALSE(overlaps(l.share, l.new_clip));
            CHECK_FALSE(overlaps(l.rec, l.undo_line));
            CHECK_FALSE(overlaps(l.mode, l.undo));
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
        CHECK(inside(grown.lane_toggle, width, 400));
        CHECK(grown.lane_toggle.h >= pun::ui::min_target_px);
        const auto six = pun::ui::layout_clip_bar(width, BottomHeight::grown, 16, false);
        CHECK(six.rows == 6);
        CHECK(six.lane.empty());
        CHECK(six.cell(5, 0).bottom() <= 400 - pun::ui::clip_bar::pad);
        // 64: the name, the overview lane, REC, + ADD LAST and HEIGHT.
        const auto folded = pun::ui::layout_clip_bar(width, BottomHeight::folded);
        CHECK(folded.rows == 0);
        for (const auto& r : {folded.name, folded.overview, folded.rec, folded.add_last, folded.height_tile}) {
            CHECK(inside(r, width, 64));
            CHECK(r.h >= pun::ui::min_target_px);
        }
        CHECK(folded.overview.right() <= folded.rec.x);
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
    c.bars = 1;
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
    c.bars = 2;
    c.notes = {note(60, 14, 4, 100), note(60, 20, 1, 90)};
    c = pun::engine::normalize(c);
    const auto p0 = pun::ui::row_cells(c, ClipRow{60}, 0, 16, {}, std::nullopt, false);
    CHECK(p0[14].run == RunPlace::start);
    CHECK(p0[15].run == RunPlace::middle);
    CHECK(p0[15].open_right);
    CHECK_FALSE(p0[14].open_right);
    const auto p1 = pun::ui::row_cells(c, ClipRow{60}, 1, 16, {}, std::nullopt, false);
    CHECK(p1[0].kind == StepKind::tie);
    CHECK(p1[0].open_left);
    CHECK(p1[0].run == RunPlace::middle);
    CHECK(p1[1].run == RunPlace::end);
    CHECK_FALSE(p1[1].open_left);
    CHECK(p1[2].run == RunPlace::none);
    CHECK(p1[4].run == RunPlace::alone);
    // A one-step note in the page's last cell isn't open.
    ClipContents e;
    e.bars = 2;
    e.notes = {note(60, 15, 1, 100), note(60, 16, 1, 100)};
    e = pun::engine::normalize(e);
    const auto q0 = pun::ui::row_cells(e, ClipRow{60}, 0, 16, {}, std::nullopt, false);
    CHECK(q0[15].run == RunPlace::alone);
    CHECK_FALSE(q0[15].open_right);
    CHECK_FALSE(pun::ui::row_cells(e, ClipRow{60}, 1, 16, {}, std::nullopt, false)[0].open_left);
}

TEST_CASE("clip bar: cells show starts, ties, heard notes, the end, the playhead and what sounds", "[ui][clip_bar]")
{
    ClipContents c;
    c.bars = 1;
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
    CHECK(pun::ui::row_cells(c, ClipRow{60}, 1, 16, {}, std::nullopt, false)[0].kind == StepKind::past_end);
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
    t.bars = 2;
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
    c.bars = 4;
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
    CHECK(pun::ui::next_length(4) == 8);
    CHECK(pun::ui::next_length(16) == 1);
    CHECK(pun::ui::next_quantize(pun::engine::LaunchQuantize::immediate) == pun::engine::LaunchQuantize::project);
    CHECK(pun::ui::kept_when(0, 12 * 60 * 1000) == "12 MIN AGO");
    CHECK(pun::ui::kept_when(0, 26 * 3600 * 1000) == "YESTERDAY");

    ClipBarUi ui;
    ui.clip_changed(5);
    // FOLLOW pages with the playhead; a page button turns it off.
    CHECK(ui.follow());
    ui.update_page(4, 2);
    CHECK(ui.page() == 2);
    ui.page_by(1, 4);
    CHECK_FALSE(ui.follow());
    CHECK(ui.page() == 3);
    ui.page_by(1, 4);
    CHECK(ui.page() == 0);
    ui.update_page(4, 3);
    CHECK(ui.page() == 0);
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
    // Another clip: pages and rows start over.
    ui.clip_changed(6);
    CHECK(ui.page() == 0);
    CHECK_FALSE(ui.row_offset_set());
    ui.continue_with(7); // a copy: nothing starts over
    CHECK(ui.clip() == 7);

    // The undo line names the newest step; steps it didn't make are EDIT.
    CHECK(ui.undo_line(5, 0) == "NOTHING TO UNDO");
    ui.pushed(5, "TAP G3 1.3.1");
    ui.pushed(5, "\xc3\x97" "2");
    CHECK(ui.undo_line(5, 2) == "UNDO \xe2\x86\x92 \xc3\x97" "2 \xc2\xb7 2 STEPS");
    ui.undone(5);
    CHECK(ui.undo_line(5, 1) == "UNDO \xe2\x86\x92 TAP G3 1.3.1 \xc2\xb7 1 STEP");
    ui.redone(5);
    CHECK(ui.undo_line(5, 2) == "UNDO \xe2\x86\x92 \xc3\x97" "2 \xc2\xb7 2 STEPS");
    CHECK(ui.undo_line(5, 3) == "UNDO \xe2\x86\x92 EDIT \xc2\xb7 3 STEPS");
    ui.copied(9, "TAP A#3 1.2.2", "CLIP_012", {"T04"});
    CHECK(ui.copy_line(9) == "COPY OF CLIP_012 \xc2\xb7 T04 KEEPS CLIP_012");
    CHECK(ui.undo_line(9, 1) == "UNDO \xe2\x86\x92 TAP A#3 1.2.2 \xc2\xb7 1 STEP");
    ui.forget_copy(9);
    CHECK(ui.copy_line(9).empty());
    for (int i = 0; i < 60; ++i) {
        ui.pushed(11, "STEP " + std::to_string(i));
    }
    CHECK(ui.undo_line(11, 50) == "UNDO \xe2\x86\x92 STEP 59 \xc2\xb7 50 STEPS");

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
    CHECK_FALSE(model.clip_bar().kept);
    CHECK(model.clip_bar().usage.tracks == std::vector<std::uint32_t>{0});

    // A RECENT CLIPS load: a clip of its own, launched in its place.
    ClipContents loaded;
    loaded.bars = 2;
    loaded.notes = {note(60, 0, 1), note(63, 4, 1)};
    const auto id = model.add_clip(loaded);
    REQUIRE(id != first);
    frame();
    REQUIRE(model.clip_bar().clip == id);
    REQUIRE(model.clip_bar().shown);
    CHECK(model.clip_bar().shown->notes().size() == 2);

    // Edits, undo, redo: one step each.
    auto r = model.edit_clip(ClipEdit::toggle(67, 2));
    CHECK(r);
    CHECK(model.clip_bar().shown->notes().size() == 3);
    CHECK(model.clip_bar().undo == 1);
    // A drag is one step.
    r = model.edit_clip(ClipEdit::length(67, 2, 2));
    r = model.edit_clip(ClipEdit::length(67, 2, 4), true);
    CHECK(model.clip_bar().undo == 2);
    CHECK(pun::ui::note_start_step(model.clip_bar().shown->contents(), 67, 5) == std::optional<std::uint32_t>(2));
    CHECK(model.undo_clip());
    CHECK(model.clip_bar().undo == 1);
    CHECK(model.clip_bar().redo == 1);
    CHECK(model.redo_clip());
    CHECK(model.clip_bar().undo == 2);
    // Contents (STEP, LENGTH, LAUNCH Q) as one edit.
    auto contents = model.clip_bar().shown->contents();
    contents.quantize = pun::engine::LaunchQuantize::beat;
    CHECK(model.edit_clip_contents(contents));
    CHECK(model.clip_bar().shown->quantize() == pun::engine::LaunchQuantize::beat);

    // Another track with no clip: the clip stays with you, as kept.
    REQUIRE(model.select_track(1));
    frame();
    CHECK(model.state().selected == 1);
    CHECK(model.clip_bar().clip == id);
    CHECK(model.clip_bar().kept);
    // Launched here: now both tracks use it.
    CHECK(model.launch_clip());
    frame();
    CHECK_FALSE(model.clip_bar().kept);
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
    // Undo of the copy step: back to the shared clip.
    r = model.undo_clip();
    REQUIRE(r);
    CHECK(r.relinked);
    CHECK(model.clip_bar().clip == id);
    frame();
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
    CHECK(model.clip_bar().kept); // the clip stays shown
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
    c.bars = 16;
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
    q.bars = 2;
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

    // FOLLOW pages with the playhead at 1/4: 16 bars are 4 pages.
    ClipBarUi ui;
    ui.clip_changed(5);
    c.step = StepLength::quarter;
    ui.update_page(pun::ui::page_count(c), pun::ui::page_of_step(c.step, 50));
    CHECK(ui.page() == 3);
    ui.page_by(1, pun::ui::page_count(c));
    CHECK(ui.page() == 0);
    CHECK_FALSE(ui.follow());
}
