// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// A scene cell's clip list (issue #328, ADR 0362), the plain part: its
// sections and their order, the rows' texts, the headers' places, the
// cursor and the scroll, the placement at the frame's edges and at 1280 /
// 1920, the controller's actions, the empty cell's look, and a pick of
// each kind against the engine (shared, NEW, RECENT) with its undo, and
// HEAR on a row (issue #330): one at a time, its stops, CUE or MAIN.

#include "support/test_samples.hpp"

#include <pun/engine/engine.hpp>
#include <pun/ui/scene_clip_list.hpp>
#include <pun/ui/scenes_view.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <string>
#include <vector>

using pun::engine::ClipContents;
using pun::engine::ClipId;
using pun::engine::ClipNote;
using pun::engine::Command;
using pun::engine::no_clip;
using pun::engine::no_scene;
using pun::engine::SceneContents;
using pun::ui::ClipList;
using pun::ui::ClipListItem;
using pun::ui::ClipListSection;
using pun::ui::ClipPickKind;
using pun::ui::ViewModel;

namespace {

ClipContents clip(const char* name, std::uint32_t bars, std::initializer_list<int> steps)
{
    ClipContents c;
    c.name = name;
    c.beats = bars * 4;
    for (const int s : steps) {
        ClipNote n;
        n.pitch = 60;
        n.start = static_cast<pun::engine::ClipTick>(s) * pun::engine::ticks_per_bar / 16;
        n.length = 120;
        c.notes.push_back(n);
    }
    return c;
}

SceneContents scene(const char* name, std::vector<ClipId> slots)
{
    SceneContents c;
    c.name = name;
    c.slots = std::move(slots);
    c.beats = 4;
    return c;
}

std::vector<std::string> names(const ClipList& l)
{
    std::vector<std::string> out;
    for (const auto& r : l.rows) {
        out.push_back(r.name);
    }
    return out;
}

std::vector<std::string> headers(const ClipList& l)
{
    std::vector<std::string> out;
    for (const auto& it : l.items) {
        if (it.kind != ClipListItem::Kind::row) {
            out.push_back(it.label);
        }
    }
    return out;
}

// A set: KICK on T01; BASS_A, BASS_B and BASS_DROP on T02 (BASS_DROP only
// playing there); HATS on T03; ORPHAN nowhere; scene 03 empty (the cell).
struct Set {
    pun::engine::Engine engine;
    bool prepared = [this] {
        engine.prepare(48000.0, 512);
        return true;
    }();
    ViewModel model{engine, [this](const Command& c) { return engine.push_command(c); }};
    ClipId kick = no_clip, bass_a = no_clip, bass_b = no_clip, drop = no_clip, hats = no_clip, orphan = no_clip;
    pun::engine::SceneId s1 = no_scene, s2 = no_scene, s3 = no_scene;
    pun::engine::SceneId playing_scene = no_scene;

    Set()
    {
        kick = model.create_clip(clip("KICK", 1, {0, 4, 8, 12}));
        bass_a = model.create_clip(clip("BASS_A", 2, {0, 3}));
        bass_b = model.create_clip(clip("BASS_B", 2, {1}));
        drop = model.create_clip(clip("BASS_DROP", 4, {0, 2}));
        hats = model.create_clip(clip("HATS", 1, {2, 6}));
        orphan = model.create_clip(clip("ORPHAN", 1, {}));
        s1 = model.create_scene(scene("INTRO", {kick, bass_b, hats}));
        s2 = model.create_scene(scene("VERSE", {kick, bass_a}));
        s3 = model.create_scene(scene("NEW", {}));
        // BASS_DROP plays on T02 (no audio device takes the launch here).
        model.set_scenes_overlay([this](ViewModel::ScenesView& v) {
            v.tracks[1].playing = drop;
            v.launch.playing = playing_scene;
        });
        (void)model.update(0.0);
    }

    pun::ui::ClipListInput input(std::size_t track = 1)
    {
        pun::ui::ClipListInput in;
        in.view = &model.scenes();
        in.clips = model.set_clips();
        in.tracks = {{0, "T01", "KICK", 0}, {1, "T02", "", 1}, {2, "T03", "HATS", 2}};
        in.scene = s3;
        in.track = track;
        in.recent = {{"BASS_ACID", 8, 12, 0}, {"ARP_UP", 4, 16, 0}};
        in.now_unix_ms = 2 * 86400 * 1000LL + 5000;
        return in;
    }
};

} // namespace

TEST_CASE("scene clip list: sections in order, rows and their texts, headers", "[ui][scenes][clip_list]")
{
    Set set;
    const auto all = set.model.set_clips();
    REQUIRE(all.size() == 6); // every clip in the set, used or not
    CHECK(std::find_if(all.begin(), all.end(), [&](const auto& c) { return c.id == set.orphan; })->uses == 0);

    const auto l = pun::ui::build_clip_list(set.input());
    CHECK(names(l) == std::vector<std::string>{"+ NEW CLIP", "BASS_DROP", "BASS_B", "BASS_A", "KICK", "HATS", "ORPHAN",
                                               "BASS_ACID", "ARP_UP"});
    CHECK(headers(l) == std::vector<std::string>{"ON T02 \xc2\xb7 THIS TRACK",
                                                 "OTHER TRACKS \xc2\xb7 PLAYS ON T02'S SOUND", "T01 KICK", "T03 HATS",
                                                 "NOT ON A TRACK", "RECENT CLIPS \xc2\xb7 EARLIER SETS"});
    CHECK(l.title == "SCENE 03 \xc2\xb7 T02");
    CHECK(l.sub == "A PICK SHARES THE CLIP HERE \xc2\xb7 NOTHING LAUNCHES");
    CHECK(l.anchor == "PICKING");
    CHECK(l.anchor_sub == "SCENE 03 \xc2\xb7 T02");
    CHECK(l.chips == std::array<std::string, 4>{"NEW", "T02", "TRACKS", "RECENT"});
    CHECK(l.starts[0] == std::optional<std::size_t>(0));
    CHECK(l.starts[1] == std::optional<std::size_t>(1));
    CHECK(l.starts[2] == std::optional<std::size_t>(4));
    CHECK(l.starts[3] == std::optional<std::size_t>(7));

    // The rows.
    CHECK(l.rows[0].kind == ClipPickKind::new_clip);
    CHECK(l.rows[0].sub == "EMPTY \xc2\xb7 1 BAR \xc2\xb7 4/4");
    CHECK(l.rows[1].kind == ClipPickKind::set_clip);
    CHECK(l.rows[1].clip == set.drop);
    CHECK(l.rows[1].on_track);
    CHECK(l.rows[1].where == "\xe2\x96\xb6 NOT IN A SCENE"); // playing here, in no scene
    CHECK(l.rows[1].sub == "4 BARS");
    CHECK(l.rows[1].colour == 1);
    CHECK(l.rows[2].where == "IN 01");
    CHECK(l.rows[3].where == "IN 02");
    CHECK(l.rows[4].where == "IN 01\xc2\xb7" "02");
    CHECK(l.rows[4].sub == "T01 \xc2\xb7 1 BAR");
    CHECK(l.rows[4].colour == 0);
    CHECK(l.rows[4].show_steps);
    CHECK(l.rows[4].steps[4]);
    CHECK_FALSE(l.rows[4].steps[5]);
    CHECK(l.rows[6].colour == pun::ui::clip_list_green);
    CHECK(l.rows[6].where == "NOT IN A SCENE");
    CHECK(l.rows[7].kind == ClipPickKind::recent);
    CHECK(l.rows[7].recent == 0);
    CHECK(l.rows[7].sub == "LIBRARY \xc2\xb7 2 BARS");
    CHECK(l.rows[7].where == "2 DAYS AGO");
    CHECK(l.rows[7].notes == 12);
    CHECK_FALSE(l.rows[7].show_steps);
    CHECK(l.rows[7].colour == pun::ui::clip_list_lavender);

    // The items' places: NEW at 0, the section header under it, the rows 56 px.
    REQUIRE(l.items.size() == l.rows.size() + 6);
    CHECK(l.items[0].y == 0);
    CHECK(l.items[1].kind == ClipListItem::Kind::section);
    CHECK(l.items[1].y == 56);
    CHECK(l.item_of(1)->y == 56 + 30);
    CHECK(l.content_h == 9 * 56 + 3 * 30 + 3 * 28); // 9 rows, 3 sections, 3 groups
    CHECK(l.row_at(56 + 30 + 10) == std::optional<std::size_t>(1));
    CHECK_FALSE(l.row_at(56 + 5)); // a header
    CHECK(l.first_cursor() == 0);

    // On T01: KICK is this track's; the bass clips go under T02.
    const auto k = pun::ui::build_clip_list(set.input(0));
    CHECK(names(k) == std::vector<std::string>{"+ NEW CLIP", "KICK", "BASS_DROP", "BASS_B", "BASS_A", "HATS", "ORPHAN",
                                               "BASS_ACID", "ARP_UP"});
    CHECK(k.title == "SCENE 03 \xc2\xb7 T01 KICK");

    // No library, no other clips: those sections and their chips go.
    auto in = set.input();
    in.recent.clear();
    in.clips.clear();
    const auto bare = pun::ui::build_clip_list(in);
    CHECK(names(bare) == std::vector<std::string>{"+ NEW CLIP"});
    CHECK_FALSE(bare.starts[1]);
    CHECK_FALSE(bare.starts[3]);

    // CHANGE CLIP (#329): the cell's clip marked; the list opens on it.
    auto ch = set.input();
    ch.current = set.bass_b;
    const auto c = pun::ui::build_clip_list(ch);
    CHECK(c.title == "CHANGE CLIP \xc2\xb7 SCENE 03 \xc2\xb7 T02");
    CHECK(c.anchor == "CHANGING");
    CHECK(c.rows[2].current);
    CHECK(c.rows[2].sub == "IN THIS CELL NOW");
    CHECK(c.first_cursor() == 2);

    // In 3/4: NEW is a bar of 3/4, lengths in its bars.
    auto three = set.input();
    three.meter = 3;
    const auto t = pun::ui::build_clip_list(three);
    CHECK(t.rows[0].sub == "EMPTY \xc2\xb7 1 BAR \xc2\xb7 3/4");
    CHECK(t.rows[0].step_count == 12);
    CHECK(t.rows[3].sub == "2 2/3 BARS"); // BASS_A: 8 beats

    // Where: a clip in many scenes names three, then counts.
    for (int i = 0; i < 3; ++i) {
        (void)set.model.create_scene(scene("MORE", {set.kick}));
    }
    (void)set.model.update(1000.0);
    CHECK(pun::ui::clip_where(set.model.scenes(), set.kick) == "IN 01\xc2\xb7" "02\xc2\xb7" "04 +2");
}

TEST_CASE("scene clip list: the cursor moves, jumps sections, scrolls into view under the pinned header",
          "[ui][scenes][clip_list]")
{
    Set set;
    const auto l = pun::ui::build_clip_list(set.input());
    CHECK(pun::ui::clip_list_move(l, 0, -1) == 0);
    CHECK(pun::ui::clip_list_move(l, 0, 3) == 3);
    CHECK(pun::ui::clip_list_move(l, 7, 50) == 8);
    // SHIFT + turn: section by section.
    CHECK(pun::ui::clip_list_jump(l, 0, 1) == 1);
    CHECK(pun::ui::clip_list_jump(l, 2, 1) == 4);
    CHECK(pun::ui::clip_list_jump(l, 5, 1) == 7);
    CHECK(pun::ui::clip_list_jump(l, 8, 1) == 8); // the last section: stays
    CHECK(pun::ui::clip_list_jump(l, 5, -1) == 4); // to this section's first row
    CHECK(pun::ui::clip_list_jump(l, 4, -1) == 1); // then the previous section's
    CHECK(pun::ui::clip_list_jump(l, 1, -1) == 0);
    CHECK(pun::ui::clip_list_start(l, ClipListSection::recent) == std::optional<std::size_t>(7));

    // The scroll: 5 rows show (280 px); the cursor stays whole and under the pinned header.
    const int body = 5 * 56;
    CHECK(pun::ui::clip_list_scroll_for(l, 0, 0, body) == 0);
    const int s8 = pun::ui::clip_list_scroll_for(l, 8, 0, body);
    CHECK(s8 == l.content_h - body); // the last row at the bottom
    const auto* last = l.item_of(8);
    CHECK(last->y + last->h == s8 + body);
    // Back up to BASS_B: its top under the pinned section header.
    const int s2 = pun::ui::clip_list_scroll_for(l, 2, s8, body);
    CHECK(s2 == l.item_of(2)->y - 30);
    CHECK(pun::ui::clip_list_clamp_scroll(l, -50, body) == 0);
    CHECK(pun::ui::clip_list_clamp_scroll(l, 99999, body) == l.content_h - body);
    // The pinned header: none at the top; this track's while in it; RECENT's at the end.
    CHECK(pun::ui::clip_list_pinned(l, 0) == nullptr);
    REQUIRE(pun::ui::clip_list_pinned(l, l.item_of(2)->y) != nullptr);
    CHECK(pun::ui::clip_list_pinned(l, l.item_of(2)->y)->section == ClipListSection::this_track);
    CHECK(pun::ui::clip_list_pinned(l, s8)->section == ClipListSection::other_tracks); // RECENT's shows in place
    CHECK(pun::ui::clip_list_pinned(l, l.item_of(7)->y)->section == ClipListSection::recent);
}

TEST_CASE("scene clip list: placement below, above, left- or right-aligned, 480 / 520 px, fewer rows when tight",
          "[ui][scenes][clip_list]")
{
    using pun::ui::Rect;
    namespace sl = pun::ui::scene_list;
    CHECK(sl::width_for(1280) == 480);
    CHECK(sl::width_for(1920) == 520);
    CHECK(sl::rows_for(1280) == 5);
    CHECK(sl::rows_for(1920) == 7);
    CHECK(sl::height_for(5) == 4 + 48 + 50 + 5 * 56 + 40);

    // 1920 x 1080, a cell high up on the left: below, left-aligned, 7 rows.
    const Rect high{16, 200, 152, 88};
    auto p = pun::ui::place_clip_list(high, 1920, 1080);
    CHECK(p.down);
    CHECK_FALSE(p.right_aligned);
    CHECK(p.rows == 7);
    CHECK(p.list == Rect{16, 292, 520, sl::height_for(7)});
    CHECK(p.bridge == Rect{36, 288, 112, 4});
    // The newest row near the bottom: upward.
    const Rect low{172, 760, 152, 88};
    p = pun::ui::place_clip_list(low, 1920, 1080);
    CHECK_FALSE(p.down);
    CHECK(p.list.bottom() == 756);
    CHECK(p.bridge.y == 756);
    // 1280 x 800, at the right edge: right-aligned with the cell.
    const Rect edge{796, 192, 152, 88};
    p = pun::ui::place_clip_list(edge, 1280, 800);
    CHECK(p.down);
    CHECK(p.right_aligned);
    CHECK(p.list.w == 480);
    CHECK(p.list.right() == edge.right());
    CHECK(p.rows == 5);
    CHECK(p.list.bottom() <= 800 - 8);
    // In the middle of a short frame: neither side has 5 rows; the larger
    // side gets as many as fit.
    const Rect mid{16, 330, 152, 88};
    p = pun::ui::place_clip_list(mid, 1280, 800);
    CHECK(p.down);
    CHECK(p.rows == (800 - 8 - (418 + 4) - sl::height_for(0)) / 56);
    CHECK(p.list.y == 422);
    CHECK(p.list.bottom() <= 792);
    // The list never leaves the frame.
    for (const Rect cell : {Rect{0, 0, 152, 88}, Rect{1128, 700, 152, 88}, Rect{560, 360, 152, 88}}) {
        for (const auto& [w, h] : {std::pair{1280, 800}, std::pair{1920, 1080}}) {
            const auto q = pun::ui::place_clip_list(cell, w, h);
            CHECK(q.list.x >= 0);
            CHECK(q.list.right() <= w);
            CHECK(q.list.y >= 0);
            CHECK(q.list.bottom() <= h);
            CHECK(q.rows >= sl::min_rows);
        }
    }

    // The list's parts and a row's.
    const auto l = pun::ui::layout_clip_list(480, 5);
    CHECK(l.title == Rect{2, 2, 476, 48});
    CHECK(l.close.right() == 478);
    CHECK(l.chips[3].right() <= 478 - 6);
    CHECK(l.body == Rect{2, 100, 476, 280});
    CHECK(l.foot.bottom() == sl::height_for(5) - 2);
    const auto row = pun::ui::layout_clip_row(476);
    CHECK(row.where.right() == 476 - 8);
    CHECK(row.steps.right() + 10 == row.where.x);
    CHECK(row.text.w >= 200);
    CHECK(row.hear.empty());
    const auto hear = pun::ui::layout_clip_row(476, 52); // room for HEAR (#330)
    CHECK(hear.hear == Rect{424, 0, 52, 56});
    CHECK(hear.where.right() == 424 - 8);
    const auto list_hear = pun::ui::layout_clip_row(476, pun::ui::scene_list::hear_w); // issue #330
    CHECK(list_hear.hear == Rect{396, 0, 80, 56});
    CHECK(list_hear.hear.w >= 44);
    CHECK(list_hear.text.w >= 120);
}

TEST_CASE("scene clip list: the controller's actions, the encoder's turns", "[ui][scenes][clip_list]")
{
    for (std::size_t i = 0; i < pun::ui::clip_list_action_count; ++i) {
        const auto a = static_cast<pun::ui::ClipListAction>(i);
        const auto name = pun::ui::clip_list_action_name(a);
        INFO(name);
        CHECK(name.starts_with("scene_list_"));
        CHECK(pun::ui::parse_clip_list_action(name) == a);
        CHECK_FALSE(pun::ui::parse_scene_action(name)); // not a grid action
    }
    CHECK_FALSE(pun::ui::parse_clip_list_action("scene_list_wobble"));
    CHECK(pun::ui::parse_clip_list_action("scene_list_hear") == pun::ui::ClipListAction::hear); // issue #330
    CHECK(pun::ui::is_clip_list_value_action("scene_list_turn"));
    CHECK_FALSE(pun::ui::is_clip_list_value_action("scene_list_next"));

    pun::ui::ClipListTurn turn;
    CHECK(turn.turn(64.0f / 127.0f) == 0); // the first message: where it is
    CHECK(turn.turn(65.0f / 127.0f) == 1);
    CHECK(turn.turn(68.0f / 127.0f) == 3);
    CHECK(turn.turn(66.0f / 127.0f) == -2);
    CHECK(turn.turn(1.0f) == 61);
    turn.reset();
    CHECK(turn.turn(0.0f) == 0);
}

TEST_CASE("scene clip list: an empty cell invites a pick in the newest scene and under the pointer",
          "[ui][scenes][clip_list]")
{
    Set set;
    const auto& v = set.model.scenes();
    pun::ui::SceneCellContext ctx;
    auto l = pun::ui::scene_cell_look(v, 1, 2, set.model.state(), ctx); // VERSE, T03: empty
    CHECK(l.kind == pun::ui::SceneCellKind::empty);
    CHECK_FALSE(l.invite);
    CHECK(l.name == "+");
    l = pun::ui::scene_cell_look(v, 2, 0, set.model.state(), ctx); // the newest scene
    CHECK(l.invite);
    CHECK(l.name == "+ CLIP");
    ctx.hover_scene = 1;
    ctx.hover_track = 2;
    CHECK(pun::ui::scene_cell_look(v, 1, 2, set.model.state(), ctx).invite);
    CHECK_FALSE(pun::ui::scene_cell_look(v, 1, 3, set.model.state(), ctx).invite);
    // A full cell never.
    CHECK_FALSE(pun::ui::scene_cell_look(v, 1, 0, set.model.state(), ctx).invite);

    // The demo states.
    for (const char* name : {"pick", "pickedge"}) {
        INFO(name);
        const auto d = pun::ui::parse_scenes_demo(name);
        REQUIRE(d);
        CHECK(d->new_scene);
        CHECK(d->pick_scene >= 0);
    }
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    ViewModel model(engine, [&](const Command& c) { return engine.push_command(c); });
    const auto setup = pun::ui::demo_scenes_setup(model, *pun::ui::parse_scenes_demo("pick"));
    CHECK(setup.scenes.size() == 10);
    (void)model.update(0.0);
    CHECK(model.scenes().scenes.back().contents.name == "SCENE 10");
}

TEST_CASE("scene clip list: a pick shares a set clip, makes a NEW one or loads a RECENT one; one undo step each",
          "[ui][scenes][clip_list]")
{
    Set set;
    auto& m = set.model;
    const auto slot = [&] { return m.scenes().find(set.s3)->contents.slots[1]; };
    auto l = pun::ui::build_clip_list(set.input());

    // A set clip: the cell points at it, shared; nothing launches.
    auto r = pun::ui::pick_clip_into(m, set.s3, 1, l.rows[2], nullptr, 4); // BASS_B
    CHECK(r.changed);
    CHECK_FALSE(r.launched);
    CHECK(r.clip == set.bass_b);
    (void)m.update(100.0);
    CHECK(slot() == set.bass_b);
    CHECK(m.scenes().clip(set.bass_b)->uses == 2); // INTRO's and this
    CHECK(m.history().undo() == pun::ui::SetHistory::Outcome::done); // the set's UNDO (issue #460)
    (void)m.update(200.0);
    CHECK(slot() == no_clip);

    // NEW: an empty clip, one bar of the set's meter, named by the store.
    const auto before = m.set_clips().size();
    r = pun::ui::pick_clip_into(m, set.s3, 1, l.rows[0], nullptr, 3);
    CHECK(r.changed);
    (void)m.update(300.0);
    CHECK(m.set_clips().size() == before + 1);
    const auto made = m.clip(r.clip);
    REQUIRE(made);
    CHECK(made->beats() == 3);
    CHECK(made->notes().empty());
    CHECK(made->name().starts_with("CLIP_"));
    CHECK(slot() == r.clip);
    CHECK(m.history().undo() == pun::ui::SetHistory::Outcome::done); // the set's UNDO (issue #460)
    (void)m.update(400.0);
    CHECK(slot() == no_clip);

    // RECENT: nothing until it is read; then the contents as a new clip.
    CHECK_FALSE(pun::ui::pick_clip_into(m, set.s3, 1, l.rows[7], nullptr, 4).changed);
    const auto acid = clip("BASS_ACID", 2, {0, 1, 3});
    r = pun::ui::pick_clip_into(m, set.s3, 1, l.rows[7], &acid, 4);
    CHECK(r.changed);
    (void)m.update(500.0);
    CHECK(slot() == r.clip);
    CHECK(m.clip(r.clip)->name() == "BASS_ACID");
    CHECK(m.clip(r.clip)->notes().size() == 3);

    // The cell's own clip (CHANGE CLIP): no change.
    auto ch = set.input();
    ch.current = r.clip;
    const auto c = pun::ui::build_clip_list(ch);
    CHECK_FALSE(pun::ui::pick_clip_into(m, set.s3, 1, c.rows[c.first_cursor()], nullptr, 4).changed);

    // A playing scene: the cell launches at its quantize.
    set.playing_scene = set.s2;
    (void)m.update(600.0);
    l = pun::ui::build_clip_list(set.input(2));
    r = pun::ui::pick_clip_into(m, set.s2, 2, l.rows[0], nullptr, 4);
    CHECK(r.changed);
    CHECK(r.launched);
    // A scene that is gone: nothing.
    CHECK_FALSE(pun::ui::pick_clip_into(m, 999, 1, l.rows[0], nullptr, 4).changed);
}

TEST_CASE("scene clip list: the cell strip's CHANGE CLIP replaces a full cell's clip, PICK CLIP and REMOVE",
          "[ui][scenes][clip_list]")
{
    // Issue #329 (ADR 0362).
    Set set;
    auto& m = set.model;
    const auto slot = [&](pun::engine::SceneId s, std::size_t t) {
        const auto& slots = m.scenes().find(s)->contents.slots;
        return t < slots.size() ? slots[t] : no_clip;
    };

    // The strip's words: a full cell CHANGE CLIP and REMOVE; an empty one
    // PICK CLIP, REMOVE dimmed.
    auto look = pun::ui::cell_strip_look(m.scenes(), set.s2, 1);
    CHECK(look.full);
    CHECK(look.clip == set.bass_a);
    CHECK(look.change == "CHANGE CLIP");
    CHECK(look.remove == "REMOVE");
    CHECK(look.remove_available);
    look = pun::ui::cell_strip_look(m.scenes(), set.s3, 1);
    CHECK_FALSE(look.full);
    CHECK(look.clip == no_clip);
    CHECK(look.change == "PICK CLIP");
    CHECK_FALSE(look.remove_available);
    CHECK_FALSE(pun::ui::cell_strip_look(m.scenes(), 999, 1).full);

    // CHANGE CLIP on VERSE's BASS_A while VERSE plays: the list marks it;
    // BASS_B replaces it and the cell launches at its quantize; one undo
    // step takes it back.
    set.playing_scene = set.s2;
    (void)m.update(100.0);
    auto in = set.input();
    in.scene = set.s2;
    in.current = pun::ui::cell_strip_look(m.scenes(), set.s2, 1).clip;
    const auto l = pun::ui::build_clip_list(in);
    CHECK(l.title.starts_with("CHANGE CLIP"));
    const auto at = [&](const char* name) {
        const auto it = std::find_if(l.rows.begin(), l.rows.end(), [&](const auto& r) { return r.name == name; });
        REQUIRE(it != l.rows.end());
        return *it;
    };
    CHECK(at("BASS_A").current);
    CHECK_FALSE(at("BASS_B").current);
    const auto r = pun::ui::pick_clip_into(m, set.s2, 1, at("BASS_B"), nullptr, 4);
    CHECK(r.changed);
    CHECK(r.launched);
    (void)m.update(200.0);
    CHECK(slot(set.s2, 1) == set.bass_b);
    CHECK(slot(set.s2, 0) == set.kick); // the rest of the scene stays
    CHECK(m.history().undo() == pun::ui::SetHistory::Outcome::done);
    (void)m.update(300.0);
    CHECK(slot(set.s2, 1) == set.bass_a);

    // REMOVE: the cell empties, one undo step brings it back.
    REQUIRE(m.set_scene_slot(set.s2, 1, no_clip));
    (void)m.update(400.0);
    CHECK(slot(set.s2, 1) == no_clip);
    CHECK(pun::ui::cell_strip_look(m.scenes(), set.s2, 1).change == "PICK CLIP");
    CHECK(m.history().undo() == pun::ui::SetHistory::Outcome::done);
    (void)m.update(500.0);
    CHECK(slot(set.s2, 1) == set.bass_a);
}

TEST_CASE("scene clip list: HEAR on a row, one at a time, its stops, CUE or MAIN", "[ui][scenes][clip_list][hear]")
{
    using pun::ui::ClipHearLook;
    using Result = pun::ui::ClipListHear::Result;
    Set set;
    auto& m = set.model;
    // T02's sound (a DC sample), so the engine's HEAR player sounds.
    set.engine.publish(1, pun::test::sampler_snapshot(pun::test::dc_sample(0.25f, 96000), 60,
                                                      pun::test::instant_envelope()));
    std::vector<float> buffer(512);
    double now = 1000.0;
    const auto block = [&] {
        float* out = buffer.data();
        set.engine.render(&out, 1, 512);
        now += 512 / 48.0;
    };
    const auto l = pun::ui::build_clip_list(set.input());
    REQUIRE(names(l).size() == 9);
    const auto& fresh = l.rows[0];  // + NEW CLIP
    const auto& drop = l.rows[1];   // BASS_DROP
    const auto& kick = l.rows[4];   // KICK
    const auto& recent = l.rows[7]; // BASS_ACID
    CHECK_FALSE(pun::ui::clip_list_can_hear(fresh));
    CHECK(pun::ui::clip_list_can_hear(drop));
    CHECK_FALSE(pun::ui::clip_list_can_hear(recent));

    pun::ui::ClipListHear hear;
    CHECK(hear.look(fresh) == ClipHearLook::none);
    CHECK(hear.look(recent) == ClipHearLook::none);
    CHECK(hear.look(kick) == ClipHearLook::idle);
    CHECK(hear.line("KICK").empty());
    CHECK(hear.toggle(m, 1, fresh, false, now) == Result::none);
    CHECK(hear.toggle(m, 1, recent, false, now) == Result::none);
    CHECK_FALSE(hear.active());
    CHECK_FALSE(hear.stop(m));

    // KICK: asked, waiting until the engine says (no CUE: on MAIN, warned).
    CHECK(hear.toggle(m, 1, kick, false, now) == Result::started);
    CHECK(hear.active());
    CHECK(hear.look(kick) == ClipHearLook::waiting);
    CHECK(hear.look(drop) == ClipHearLook::idle);
    CHECK(hear.warns());
    CHECK(hear.line("KICK") == "KICK FROM THE NEXT BAR ON MAIN \xc2\xb7 THE AUDIENCE HEARS IT");
    CHECK_FALSE(hear.poll(m.hear_status(), now)); // no block yet: still asked
    CHECK(hear.active());
    // A block: stopped transport, it plays at once.
    block();
    auto s = m.hear_status();
    CHECK(s.state == pun::engine::HearState::playing);
    CHECK(s.clip == set.kick);
    CHECK(s.track == 1);
    CHECK(hear.poll(s, now));
    CHECK(hear.playing());
    CHECK(hear.look(kick) == ClipHearLook::playing);
    CHECK(hear.line("KICK") == "HEARING KICK ON MAIN \xc2\xb7 THE AUDIENCE HEARS IT");
    CHECK_FALSE(hear.poll(m.hear_status(), now)); // nothing new

    // On CUE (the engine's status says so): no warning.
    auto cue = s;
    cue.on_cue = true;
    CHECK(hear.poll(cue, now));
    CHECK_FALSE(hear.warns());
    CHECK(hear.line("KICK") == "HEARING KICK ON CUE");

    // One at a time: BASS_DROP replaces it; a second tap stops it.
    CHECK(hear.toggle(m, 1, drop, false, now) == Result::started);
    CHECK(hear.look(kick) == ClipHearLook::idle);
    CHECK(hear.look(drop) == ClipHearLook::waiting);
    block();
    CHECK(m.hear_status().clip == set.drop);
    CHECK(hear.poll(m.hear_status(), now));
    CHECK(hear.look(drop) == ClipHearLook::playing);
    CHECK(hear.toggle(m, 1, drop, false, now) == Result::stopped);
    CHECK_FALSE(hear.active());
    CHECK(hear.look(drop) == ClipHearLook::idle);
    block();
    CHECK(m.hear_status().state == pun::engine::HearState::off);

    // The list closes or picks: stop().
    CHECK(hear.toggle(m, 1, kick, false, now) == Result::started);
    block();
    CHECK(hear.poll(m.hear_status(), now));
    CHECK(hear.stop(m));
    CHECK_FALSE(hear.active());
    block();
    CHECK(m.hear_status().state == pun::engine::HearState::off);

    // STOP ALL and PANIC stop it in the engine; the list follows.
    for (const bool panic : {false, true}) {
        INFO(panic);
        CHECK(hear.toggle(m, 1, kick, false, now) == Result::started);
        block();
        CHECK(hear.poll(m.hear_status(), now));
        CHECK(hear.playing());
        CHECK((panic ? m.panic() : m.stop_all()));
        block();
        CHECK(hear.poll(m.hear_status(), now));
        CHECK_FALSE(hear.active());
    }

    // A start the engine never answers (no audio running) is let go.
    CHECK(hear.toggle(m, 1, kick, true, now) == Result::started);
    CHECK(hear.on_cue()); // CUE live: there until the engine says
    CHECK_FALSE(hear.poll(pun::engine::HearStatus{}, now + pun::ui::ClipListHear::answer_ms - 1.0));
    CHECK(hear.poll(pun::engine::HearStatus{}, now + pun::ui::ClipListHear::answer_ms + 1.0));
    CHECK_FALSE(hear.active());
}
