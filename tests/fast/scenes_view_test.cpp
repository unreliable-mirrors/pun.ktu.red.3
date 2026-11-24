// The SCENES view's plain part (issue #88; ADR 0074, 0098-0100, 0107): the
// layout under the TRACKS row at 1280 / 1920 / 2560 and every bottom height,
// the texts and scene edits, every cell state and the launch column's looks,
// the pinned tabs, the strips' layouts, the actions' names, and the view
// model's scenes, launches, follow actions and edits against the engine.

#include <pun/engine/engine.hpp>
#include <pun/ui/frame_layout.hpp>
#include <pun/ui/scenes_view.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <vector>

using pun::engine::ClipContents;
using pun::engine::ClipId;
using pun::engine::ClipNote;
using pun::engine::Command;
using pun::engine::LaunchQuantize;
using pun::engine::no_clip;
using pun::engine::no_scene;
using pun::engine::SceneContents;
using pun::engine::SceneId;
using pun::engine::SceneThen;
using pun::engine::TransportAction;
using pun::ui::SceneCellKind;
using pun::ui::ScenePlay;
using pun::ui::ViewModel;

namespace {

bool overlaps(const pun::ui::Rect& a, const pun::ui::Rect& b)
{
    return !a.empty() && !b.empty() && a.x < b.right() && b.x < a.right() && a.y < b.bottom() && b.y < a.bottom();
}

// The SCENES block (the ■ row and the grid) in a window.
pun::ui::ScenesLayout block(int width, int height, pun::ui::BottomHeight bottom)
{
    pun::ui::FrameOptions o;
    o.width = width;
    o.height = height;
    o.view = pun::ui::View::scenes;
    o.bottom = bottom;
    const auto f = pun::ui::layout_frame(o);
    return pun::ui::layout_scenes(f.stop_row.w, f.scene_grid.bottom() - f.stop_row.y);
}

ClipContents clip(const char* name, std::uint32_t bars, std::initializer_list<int> steps)
{
    ClipContents c;
    c.name = name;
    c.bars = bars;
    for (const int s : steps) {
        ClipNote n;
        n.pitch = 60;
        n.start = static_cast<pun::engine::ClipTick>(s) * pun::engine::ticks_per_bar / 16;
        n.length = 120;
        c.notes.push_back(n);
    }
    return c;
}

SceneContents scene(const char* name, std::vector<ClipId> slots, std::uint32_t bars, SceneThen then = SceneThen::loop)
{
    SceneContents c;
    c.name = name;
    c.slots = std::move(slots);
    c.bars = bars;
    c.then = then;
    return c;
}

} // namespace

TEST_CASE("scenes: the block under the TRACKS row at 1280, 1920 and 2560 and every bottom height", "[ui][scenes]")
{
    using pun::ui::BottomHeight;
    // 0074: 7 scenes at 1920 x 1080 with the bottom row at 220, 5 at 400; at
    // 64 the room the chain gives up (9).
    CHECK(block(1920, 1080, BottomHeight::normal).rows == 7);
    CHECK(block(1920, 1080, BottomHeight::grown).rows == 5);
    CHECK(block(1920, 1080, BottomHeight::folded).rows == 9);
    // 1280 x 800 (0116: SCENES keeps 400).
    CHECK(block(1280, 800, BottomHeight::normal).rows == 4);
    CHECK(block(1280, 800, BottomHeight::grown).rows == 2);
    CHECK(block(1280, 800, BottomHeight::folded).rows == 6);

    for (const int width : {1280, 1366, 1920, 2560, 3440}) {
        const auto l = block(width, 1080, BottomHeight::normal);
        const auto row = pun::ui::layout_tracks_row(l.width);
        INFO(width);
        CHECK(l.columns == row.visible);
        CHECK(l.launch_x == row.add.x); // under + ADD (0107)
        CHECK(l.stop_all.x == row.add.x);
        CHECK(l.put.x == row.mute.x);
        for (int c = 0; c < l.columns; ++c) {
            const auto stop = pun::ui::stop_rect(l, c);
            const auto cell = pun::ui::scene_cell_rect(l, 0, c);
            CHECK(stop.x == pun::ui::cell_rect(row, c).x); // the columns line up with the row's cells
            CHECK(cell.x == stop.x);
            CHECK(cell.w == 152);
            CHECK(cell.h == 88);
            CHECK(stop.h == 44);
        }
        for (int r = 0; r < l.rows; ++r) {
            const auto play = pun::ui::play_rect(l, r);
            const auto info = pun::ui::info_rect(l, r);
            CHECK(play.w == 60);
            CHECK(play.h == 88);
            CHECK_FALSE(overlaps(play, info));
            CHECK(info.right() == l.launch_x + 192);
            CHECK(pun::ui::scene_row_rect(l, r).bottom() <= l.height);
            if (r > 0) {
                CHECK(pun::ui::scene_cell_rect(l, r, 0).y - pun::ui::scene_cell_rect(l, r - 1, 0).bottom() == 4);
            }
            CHECK_FALSE(overlaps(pun::ui::scene_cell_rect(l, r, l.columns - 1), pun::ui::launch_rect(l, r)));
        }
        CHECK(pun::ui::pin_rect(l, true).y == l.grid.y);
        CHECK(pun::ui::pin_rect(l, false).bottom() == pun::ui::launch_rect(l, l.rows - 1).bottom());
        CHECK(l.stop_all.w >= 44);
        CHECK(l.put.w >= 44);
    }
}

TEST_CASE("scenes: texts, scene edits and the actions' names", "[ui][scenes]")
{
    using namespace pun::ui;
    CHECK(scene_number(0) == "01");
    CHECK(scene_number(11) == "12");
    CHECK(bars_text(1) == "1 BAR");
    CHECK(bars_text(8) == "8 BARS");
    CHECK(quantize_text(LaunchQuantize::project) == "GLOBAL");
    CHECK(quantize_text(LaunchQuantize::beat) == "BEAT");

    ViewModel::ScenesView v;
    v.scenes.resize(3);
    for (std::size_t i = 0; i < 3; ++i) {
        v.scenes[i].id = static_cast<SceneId>(10 + i);
        v.scenes[i].contents.name = "S" + std::to_string(i);
        v.scenes[i].length_bars = 4;
    }
    auto& c = v.scenes[0].contents;
    c.bars = 8;
    c.then = SceneThen::next;
    c.repeat = 2;
    v.scenes[0].length_bars = 8;
    CHECK(follow_text(v.scenes[0], v) == "8 BARS \xe2\x96\xb8 NEXT \xc3\x97" "2");
    c.bars = SceneContents::auto_bars;
    c.then = SceneThen::go_to;
    c.go_to = 12;
    c.repeat = 1;
    v.scenes[0].length_bars = 4;
    CHECK(follow_text(v.scenes[0], v) == "AUTO 4 BARS \xe2\x96\xb8 GO TO 03");
    c.go_to = 99; // deleted
    CHECK(then_text(c, v) == "GO TO ?");
    CHECK(scene_title(v, 11) == "02 S1");

    // Length: AUTO starts from its length now; 1..256.
    auto e = with_length(c, 4, +1);
    CHECK(e.bars == 5);
    e = with_length(e, 5, -10);
    CHECK(e.bars == 1);
    CHECK(with_auto(e, 3).is_auto());
    CHECK(with_auto(with_auto(e, 3), 3).bars == 3);
    e.bars = 256;
    CHECK(with_length(e, 256, 1).bars == 256);
    // THEN cycles; GO TO cycles over the order (itself included) and sets THEN.
    SceneContents t;
    CHECK(with_next_then(t).then == SceneThen::next);
    CHECK(with_next_then(with_next_then(with_next_then(with_next_then(t)))).then == SceneThen::loop);
    auto g = with_go_to(t, 10, v, 1);
    CHECK(g.then == SceneThen::go_to);
    CHECK(g.go_to == 11);
    g = with_go_to(g, 10, v, 1);
    CHECK(g.go_to == 12);
    g = with_go_to(g, 10, v, 1);
    CHECK(g.go_to == 10);
    CHECK(with_go_to(g, 10, v, -1).go_to == 12);
    // Repeat 1..99; quantize cycles.
    CHECK(with_repeat(t, -1).repeat == 1);
    CHECK(with_repeat(t, 200).repeat == 99);
    CHECK(with_next_quantize(t).quantize != t.quantize);

    // Beats to go: bar (bpb - beat), beat 1, now 0.
    TransportView tr;
    tr.beats_per_bar = 4;
    tr.beat = 1;
    CHECK(beats_to_go(LaunchQuantize::bar, tr) == 3);
    CHECK(beats_to_go(LaunchQuantize::project, tr) == 3);
    CHECK(beats_to_go(LaunchQuantize::beat, tr) == 1);
    CHECK(beats_to_go(LaunchQuantize::immediate, tr) == 0);

    // Actions round-trip; bad names are refused.
    using K = SceneActionKind;
    for (const SceneAction a : {SceneAction{K::launch, 12}, SceneAction{K::slot, 3}, SceneAction{K::cell, 2, 7},
                                SceneAction{K::stop, 16}, SceneAction{K::stop_all}, SceneAction{K::put}, SceneAction{K::up},
                                SceneAction{K::down}, SceneAction{K::add}}) {
        INFO(scene_action_name(a));
        const auto back = parse_scene_action(scene_action_name(a));
        REQUIRE(back);
        CHECK(*back == a);
    }
    CHECK(scene_action_name({K::cell, 2, 7}) == "scene_cell_2_7");
    CHECK(scene_action_name({K::stop_all}) == "scene_stop_all");
    for (const char* bad : {"scene_launch_0", "scene_launch_", "scene_slot_9", "scene_cell_9_1", "scene_cell_1",
                            "scene_stop_17", "scene_launchx", "track_select_1", "scene_"}) {
        INFO(bad);
        CHECK_FALSE(parse_scene_action(bad));
    }
}

TEST_CASE("scenes: every cell state reads by shape, the launch column, the STOP tiles and the pinned tabs", "[ui][scenes]")
{
    using namespace pun::ui;
    ViewModel::ScenesView v;
    v.scenes.resize(3);
    for (std::size_t i = 0; i < 3; ++i) {
        v.scenes[i].id = static_cast<SceneId>(i + 1);
        v.scenes[i].contents.name = i == 0 ? "VERSE" : i == 1 ? "DROP" : "OUTRO";
        v.scenes[i].contents.slots.assign(16, no_clip);
        v.scenes[i].length_bars = 4;
    }
    v.scenes[0].contents.slots[0] = 100; // KICK in VERSE and DROP
    v.scenes[1].contents.slots[0] = 100;
    v.scenes[0].contents.slots[1] = 200; // BASS_A in VERSE, BASS_B in DROP
    v.scenes[1].contents.slots[1] = 201;
    v.scenes[0].contents.slots[2] = 300; // LEAD (linked) in VERSE only
    v.scenes[0].contents.then = SceneThen::next;
    const auto add_clip = [&](ClipId id, const char* name, std::uint32_t bars, std::size_t uses, bool linked) {
        ViewModel::SceneClip c;
        c.id = id;
        c.name = name;
        c.bars = bars;
        c.uses = uses;
        c.linked = linked;
        c.first_bar[0] = true;
        c.first_bar[8] = true;
        v.clips.push_back(c);
    };
    add_clip(100, "KICK_4F", 1, 2, false);
    add_clip(200, "BASS_A", 2, 1, false);
    add_clip(201, "BASS_B", 2, 1, false);
    add_clip(300, "LEAD_HOOK", 4, 1, true);
    ViewState st;
    st.transport.beats_per_bar = 4;
    st.transport.beat = 0;
    SceneCellContext ctx;

    // Nothing plays: clips with their tags, an empty cell.
    auto k = scene_cell_look(v, 0, 0, st, ctx);
    CHECK(k.kind == SceneCellKind::clip);
    CHECK(k.name == "KICK_4F");
    CHECK(k.meta == "1 BAR");
    CHECK(k.tag == "\xc3\x97" "2");
    CHECK_FALSE(k.tag_filled);
    CHECK(k.steps[0]);
    CHECK(k.steps[8]);
    CHECK_FALSE(k.steps[1]);
    CHECK_FALSE(k.filled);
    CHECK(scene_cell_look(v, 0, 2, st, ctx).tag == "LNK");
    CHECK(scene_cell_look(v, 0, 2, st, ctx).tag_filled);
    CHECK(scene_cell_look(v, 1, 2, st, ctx).kind == SceneCellKind::empty);
    CHECK(scene_row_look(v, 0, st, true).status == "Q GLOBAL");
    CHECK(scene_row_look(v, 0, st, true).play == ScenePlay::idle);

    // VERSE playing (tracks 0 and 1 from its launch): filled, the playhead.
    v.launch.playing = 1;
    v.tracks[0].playing = 100;
    v.tracks[0].scene = 1;
    v.tracks[1].playing = 200;
    v.tracks[1].scene = 1;
    st.tracks[1].clip = 200;
    st.tracks[1].steps = 32;
    st.tracks[1].step = 20;
    st.scene.playing = 1;
    st.scene.bars = 4;
    st.scene.bar = 1;
    st.scene.repeats = 2;
    st.scene.then_scene = 2;
    k = scene_cell_look(v, 0, 1, st, ctx);
    CHECK(k.kind == SceneCellKind::playing);
    CHECK(k.filled);
    CHECK(k.meta == "2/2 \xc2\xb7 2 BARS");
    CHECK(k.playhead > 0.6f);
    CHECK(k.playhead < 0.7f);
    // The same clip in DROP's row is not sounding (one filled cell per column).
    CHECK(scene_cell_look(v, 1, 0, st, ctx).kind == SceneCellKind::clip);
    auto row = scene_row_look(v, 0, st, true);
    CHECK(row.play == ScenePlay::playing);
    CHECK(row.play_text == "PLAYING");
    CHECK(row.status == "HAND \xc2\xb7 BAR 2/4 \xc2\xb7 1/2");
    CHECK(row.progress > 0.24f);
    CHECK(row.progress < 0.26f);
    CHECK(stop_look(v, 0, st).lit);
    CHECK_FALSE(stop_look(v, 5, st).lit);

    // The last bar of the last pass: THEN on the playing row, FOLLOW NEXT
    // (dashed, steady) on the target.
    st.scene.bar = 3;
    st.scene.pass = 1;
    CHECK(follow_next(v, st) == 2);
    CHECK(scene_row_look(v, 0, st, true).status == "THEN \xe2\x96\xb8 02 DROP");
    row = scene_row_look(v, 1, st, true);
    CHECK(row.status == "FOLLOW NEXT");
    CHECK(row.status_dashed);
    st.scene.bar = 1;
    st.scene.pass = 0;

    // DROP launched: its cells wait (the armed fill blinks), KICK is the same
    // clip (it restarts with DROP: VERSE's cell stays filled), BASS_A is being
    // replaced, LEAD stops.
    v.launch.pending = 2;
    st.scene.pending = 2;
    st.scene.launch_pending = true;
    v.tracks[0].pending = 100;
    v.tracks[0].pending_scene = 2;
    v.tracks[1].pending = 201;
    v.tracks[1].pending_scene = 2;
    v.tracks[2].playing = 300;
    v.tracks[2].scene = 1;
    st.tracks[2].stop_pending = true;
    st.transport.beat = 1;
    ctx.blink_on = true;
    k = scene_cell_look(v, 1, 1, st, ctx);
    CHECK(k.kind == SceneCellKind::pending);
    CHECK(k.pending_fill);
    CHECK(k.meta == "WAIT \xc2\xb7 3 TO GO");
    ctx.blink_on = false;
    CHECK_FALSE(scene_cell_look(v, 1, 1, st, ctx).pending_fill);
    CHECK(scene_cell_look(v, 1, 0, st, ctx).kind == SceneCellKind::pending);
    CHECK(scene_cell_look(v, 0, 0, st, ctx).kind == SceneCellKind::playing);
    k = scene_cell_look(v, 0, 1, st, ctx);
    CHECK(k.kind == SceneCellKind::replaced);
    CHECK(k.next == "NEXT \xe2\x96\xb8 BASS_B");
    CHECK(k.filled);
    k = scene_cell_look(v, 0, 2, st, ctx);
    CHECK(k.kind == SceneCellKind::stop_pending);
    CHECK(k.dashed); // blink off: the dashed frame
    CHECK_FALSE(k.filled);
    ctx.blink_on = true;
    CHECK(scene_cell_look(v, 0, 2, st, ctx).filled); // blink on: filled
    CHECK(stop_look(v, 2, st).waiting);
    row = scene_row_look(v, 1, st, true);
    CHECK(row.play == ScenePlay::pending);
    CHECK(row.armed_fill);
    CHECK(row.play_text == "3 TO GO");
    CHECK(row.status == "WAIT \xc2\xb7 NEXT BAR");
    CHECK_FALSE(scene_row_look(v, 1, st, false).armed_fill);
    // A hand launch waits: no FOLLOW NEXT.
    st.scene.bar = 3;
    st.scene.pass = 1;
    CHECK(follow_next(v, st) == no_scene);

    // Recording into the clip that plays: the double frame.
    st.tracks[1].recording = true;
    v.tracks[1].pending = no_clip;
    CHECK(scene_cell_look(v, 0, 1, st, ctx).kind == SceneCellKind::recording);
    CHECK(scene_cell_look(v, 0, 1, st, ctx).glyph == SceneGlyph::rec);

    // PUT: empty cells are targets naming the clip; filled cells keep their look.
    ctx.put = true;
    ctx.put_clip = 201;
    k = scene_cell_look(v, 1, 3, st, ctx);
    CHECK(k.kind == SceneCellKind::put_target);
    CHECK(k.dashed);
    CHECK(k.name == "+ PUT");
    CHECK(k.meta == "BASS_B");
    CHECK(scene_cell_look(v, 1, 0, st, ctx).kind != SceneCellKind::put_target);

    // Pins: scrolled to row 1 with 1 row on screen, VERSE (playing) pins to
    // the top; OUTRO pending pins to the bottom.
    RowScroll scroll;
    scroll.set_offset(1, 4, 1);
    auto pins = scene_pins(scroll, 1, 0, 2, std::nullopt);
    REQUIRE(pins.top);
    CHECK(pins.top->index == 0);
    CHECK(pins.top->kind == ScenePinKind::playing);
    REQUIRE(pins.bottom);
    CHECK(pins.bottom->kind == ScenePinKind::pending);
    CHECK(pin_text(v, *pins.top) == "01 VERSE \xc2\xb7 PLAYING");
    pins = scene_pins(scroll, 1, 1, std::nullopt, 2);
    CHECK_FALSE(pins.top);
    REQUIRE(pins.bottom);
    CHECK(pins.bottom->kind == ScenePinKind::follow_next);
}

TEST_CASE("scenes: the strips fit 44 px targets on one row at 1280, 1920 and 2560", "[ui][scenes]")
{
    using namespace pun::ui;
    for (const int window : {1280, 1920, 2560}) {
        const auto l = block(window, 1080, BottomHeight::normal);
        const int w = scene_row_rect(l, 0).w;
        INFO(window << " " << w);
        const auto s = layout_scene_strip(w);
        const std::vector<Rect> parts{s.name, s.len_minus, s.len,  s.len_plus, s.auto_len, s.then, s.go_prev,
                                      s.go_to, s.go_next,  s.rep_minus, s.rep, s.rep_plus, s.quantize, s.chain,
                                      s.dup,  s.move_up,   s.move_down, s.undo, s.redo,  s.del,  s.done};
        for (std::size_t i = 0; i < parts.size(); ++i) {
            INFO(i);
            CHECK(parts[i].w >= 44);
            CHECK(parts[i].h >= 42);
            CHECK(parts[i].right() <= w);
            CHECK(parts[i].bottom() <= scenes::row_h);
            for (std::size_t j = i + 1; j < parts.size(); ++j) {
                CHECK_FALSE(overlaps(parts[i], parts[j]));
            }
            CHECK_FALSE(overlaps(parts[i], s.reads));
        }
        CHECK(s.del.w == 88); // the two-step delete: two 44 px cells
        const auto c = layout_cell_strip(w);
        const std::vector<Rect> cparts{c.put, c.share, c.quantize, c.copy, c.paste, c.clear, c.done};
        for (std::size_t i = 0; i < cparts.size(); ++i) {
            CHECK(cparts[i].w >= 44);
            CHECK(cparts[i].right() <= w);
            CHECK_FALSE(overlaps(cparts[i], c.info));
            for (std::size_t j = i + 1; j < cparts.size(); ++j) {
                CHECK_FALSE(overlaps(cparts[i], cparts[j]));
            }
        }
    }
}

TEST_CASE("scenes: the view model polls scenes and clips, launches scenes and cells, counts follow actions and edits",
          "[ui][scenes]")
{
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    ViewModel model(engine, [&](const Command& c) { return engine.push_command(c); });
    double now = 0.0;
    std::vector<float> buffer(512);
    std::uint32_t dirty = 0;
    const auto run = [&](std::int64_t frames) {
        float* out = buffer.data();
        dirty = 0;
        while (frames > 0) {
            const auto n = static_cast<std::uint32_t>(std::min<std::int64_t>(512, frames));
            engine.render(&out, 1, n);
            frames -= n;
            now += n / 48.0;
            dirty |= model.update(now);
        }
    };
    (void)model.update(now);
    CHECK(model.scenes().scenes.empty());

    const auto kick = model.create_clip(clip("KICK_4F", 1, {0, 4, 8, 12}));
    const auto bass = model.create_clip(clip("BASS_A", 2, {0, 3}));
    const auto lead = model.create_clip(clip("LEAD", 1, {2}));
    REQUIRE(kick != no_clip);
    const auto verse = model.create_scene(scene("VERSE", {kick, bass, lead}, 1, SceneThen::next));
    const auto drop = model.create_scene(scene("DROP", {kick}, 1));
    REQUIRE(verse != no_scene);
    run(512);
    const auto& v = model.scenes();
    REQUIRE(v.scenes.size() == 2);
    CHECK(v.scenes[0].id == verse);
    CHECK(v.scenes[0].contents.slots.size() == engine.track_count()); // one slot per engine track
    CHECK(v.scenes[1].contents.name == "DROP");
    REQUIRE(v.clip(kick) != nullptr);
    CHECK(v.clip(kick)->uses == 2);   // two slots
    CHECK(v.clip(kick)->first_bar[4]);
    CHECK_FALSE(v.clip(kick)->first_bar[5]);
    CHECK(v.clip(bass)->uses == 1);

    // A scene launch: pending until the bar line, then every track plays it.
    REQUIRE(engine.push_command(Command::make_transport(TransportAction::start)));
    run(2048);
    CHECK(model.launch_scene(verse));
    run(1024);
    CHECK(v.launch.pending == verse);
    CHECK((dirty & pun::ui::dirty_scenes) != 0);
    pun::ui::SceneCellContext ctx;
    CHECK(pun::ui::scene_cell_look(v, 0, 0, model.state(), ctx).kind == SceneCellKind::pending);
    CHECK(pun::ui::scene_row_look(v, 0, model.state(), true).play == ScenePlay::pending);
    run(96000); // past the bar line (120 BPM: 96000 frames a bar)
    CHECK(v.launch.playing == verse);
    CHECK(v.tracks[0].playing == kick);
    CHECK(v.tracks[0].scene == verse);
    CHECK(v.tracks[1].playing == bass);
    CHECK(pun::ui::scene_cell_look(v, 0, 1, model.state(), ctx).kind == SceneCellKind::playing);
    CHECK(pun::ui::scene_cell_look(v, 1, 0, model.state(), ctx).kind == SceneCellKind::clip);
    // VERSE is 1 bar, THEN NEXT: its last bar now, DROP follows next.
    CHECK(pun::ui::follow_next(v, model.state()) == drop);
    CHECK(pun::ui::scene_row_look(v, 1, model.state(), true).status == "FOLLOW NEXT");
    CHECK(pun::ui::scene_row_look(v, 0, model.state(), true).status == "THEN \xe2\x96\xb8 02 DROP");
    run(96000); // the follow action lands
    CHECK(v.launch.playing == drop);
    CHECK(model.state().scene.source == static_cast<std::uint8_t>(pun::engine::SceneLaunchSource::follow));
    CHECK(pun::ui::scene_row_look(v, 1, model.state(), true).status.rfind("FOLLOW", 0) == 0);
    CHECK(v.tracks[1].playing == no_clip); // DROP's empty slot stopped BASS
    CHECK(pun::ui::scene_cell_look(v, 1, 0, model.state(), ctx).kind == SceneCellKind::playing);

    // A cell alone: VERSE's BASS on track 1, tagged with VERSE; DROP plays on.
    CHECK(model.launch_cell(verse, 1));
    run(1024);
    CHECK(pun::ui::scene_cell_look(v, 0, 1, model.state(), ctx).kind == SceneCellKind::pending);
    run(96000);
    CHECK(v.tracks[1].playing == bass);
    CHECK(v.tracks[1].scene == verse);
    CHECK(v.launch.playing == drop);
    CHECK(pun::ui::scene_cell_look(v, 0, 1, model.state(), ctx).kind == SceneCellKind::playing);

    // ■ STOP on one track: the stop waits (the cell alternates), then lands.
    CHECK(model.stop_track(1));
    run(1024);
    CHECK(model.state().tracks[1].stop_pending);
    CHECK(pun::ui::scene_cell_look(v, 0, 1, model.state(), ctx).kind == SceneCellKind::stop_pending);
    CHECK(pun::ui::stop_look(v, 1, model.state()).waiting);
    run(96000);
    CHECK(v.tracks[1].playing == no_clip);
    // STOP ALL.
    CHECK(model.stop_all());
    run(96000 + 1024);
    CHECK(v.launch.playing == no_scene);
    CHECK(v.tracks[0].playing == no_clip);

    // Edits: PUT with undo, the uses follow.
    REQUIRE(model.set_scene_slot(drop, 2, lead));
    CHECK(v.find(drop)->contents.slots[2] == lead);
    CHECK(v.find(drop)->undo == 1);
    CHECK(v.clip(lead)->uses == 2);
    REQUIRE(model.undo_scene(drop));
    CHECK(v.find(drop)->contents.slots[2] == no_clip);
    CHECK(v.find(drop)->redo == 1);
    REQUIRE(model.redo_scene(drop));
    CHECK(v.find(drop)->contents.slots[2] == lead);
    // Length, THEN, repeat through edit_scene.
    REQUIRE(model.edit_scene(drop, pun::ui::with_repeat(pun::ui::with_length(v.find(drop)->contents, 1, 3), 2)));
    CHECK(v.find(drop)->contents.bars == 4);
    CHECK(v.find(drop)->contents.repeat == 3);
    CHECK(v.find(drop)->length_bars == 4);
    // DUP right after, MOVE, the two-step delete and its undo.
    const auto copy = model.duplicate_scene(verse);
    REQUIRE(copy != no_scene);
    REQUIRE(v.scenes.size() == 3);
    CHECK(v.scenes[1].id == copy);
    CHECK(v.scenes[1].contents.slots == v.scenes[0].contents.slots);
    CHECK(model.move_scene(copy, +1));
    CHECK(v.scenes[2].id == copy);
    CHECK_FALSE(model.move_scene(copy, +1)); // the last
    CHECK(model.delete_scene(copy));
    CHECK(v.scenes.size() == 2);
    CHECK(v.deleted == 1);
    CHECK(model.undo_delete_scene() == copy);
    CHECK(v.scenes.size() == 3);
    // CAPTURE: what plays now (VERSE's cells launched again).
    CHECK(model.launch_scene(verse));
    run(96000 + 1024);
    const auto captured = model.capture_scene();
    REQUIRE(v.find(captured) != nullptr);
    CHECK(v.find(captured)->contents.slots[0] == kick);
    CHECK(v.find(captured)->contents.slots[1] == bass);
    CHECK(v.scenes.back().id == captured);
    // The cell strip: LINKED, and the clip's launch quantize from a cell
    // (KICK has other uses: a copy for that slot, 0098).
    CHECK(model.set_clip_linked_of(lead, true));
    CHECK(v.clip(lead)->linked);
    CHECK(pun::ui::scene_cell_look(v, 0, 2, model.state(), ctx).tag == "LNK");
    const auto r = model.set_cell_quantize(drop, 0, LaunchQuantize::beat);
    CHECK(r.clip != no_clip);
    const auto drop_kick = v.find(drop)->contents.slots[0];
    CHECK(drop_kick != kick);
    REQUIRE(v.clip(drop_kick) != nullptr);
    CHECK(v.clip(drop_kick)->quantize == LaunchQuantize::beat);
    CHECK(v.find(verse)->contents.slots[0] == kick);
}

TEST_CASE("scenes: the demo states make scenes and clips and set the launches", "[ui][scenes]")
{
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    ViewModel model(engine, [&](const Command& c) { return engine.push_command(c); });
    for (const char* name : {"empty", "grid", "playing", "pending", "follow", "cell", "scrolled", "put", "strip", "cellstrip"}) {
        INFO(name);
        CHECK(pun::ui::parse_scenes_demo(name));
    }
    CHECK_FALSE(pun::ui::parse_scenes_demo("nope"));
    const auto d = *pun::ui::parse_scenes_demo("pending");
    const auto setup = pun::ui::demo_scenes_setup(model, d);
    CHECK(setup.scenes.size() == 9);
    CHECK(setup.clips.size() == 24);
    CHECK(setup.put_clip != no_clip);
    model.set_scenes_overlay([&](ViewModel::ScenesView& view) { pun::ui::demo_scenes_view(view, d, setup); });
    model.set_state_overlay([&](pun::ui::ViewState& state, double now) {
        pun::ui::demo_scenes_state(state, model.scenes(), d, now);
    });
    (void)model.update(1000.0);
    const auto& v = model.scenes();
    CHECK(v.launch.playing == setup.scenes[1]);
    CHECK(v.launch.pending == setup.scenes[3]);
    CHECK(model.state().scene.playing == setup.scenes[1]);
    CHECK(v.find(setup.scenes[4])->contents.then == SceneThen::go_to);
    CHECK(v.find(setup.scenes[4])->contents.go_to == setup.scenes[1]);
    pun::ui::SceneCellContext ctx;
    CHECK(pun::ui::scene_cell_look(v, 1, 0, model.state(), ctx).kind == SceneCellKind::playing);
    CHECK(pun::ui::scene_cell_look(v, 1, 1, model.state(), ctx).kind == SceneCellKind::replaced);
    CHECK(pun::ui::scene_cell_look(v, 1, 4, model.state(), ctx).kind == SceneCellKind::stop_pending);
    CHECK(pun::ui::scene_cell_look(v, 3, 1, model.state(), ctx).kind == SceneCellKind::pending);
}
