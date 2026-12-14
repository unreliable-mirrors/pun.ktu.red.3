// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The SONG CHAIN strip's plain part (issue #146; ADR 0170, 0171): tile
// widths and the bar cells, ◆, the map's proportions and playhead, the time
// and NOW · NEXT texts, the line's layout at 64 / 220 / 400, scrolling to
// keep the playing step in view, the tiles' looks, the view model's chain
// against a rendering engine, and the demo. Issue #147, editing at 400: the
// edit strip and picker layouts, the selection, the picker, values and
// drags, the edit strip's texts, the heights, IN CHAIN, the undo focus, and
// the view model's edits with undo.
// Issue #149: the learn actions (names, the mapping file, the targets) and
// what a learned control does.

#include <pun/engine/engine.hpp>
#include <pun/platform/mapping_file.hpp>
#include <pun/ui/scenes_view.hpp>
#include <pun/ui/song_chain.hpp>
#include <pun/ui/switcher.hpp>
#include <pun/ui/top_bar.hpp>

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <vector>

using pun::engine::ChainPositionEvent;
using pun::engine::ChainStep;
using pun::engine::Command;
using pun::ui::BottomHeight;
using pun::ui::ChainSpan;
using pun::ui::ViewModel;

namespace {

ViewModel::ChainStepRow row(pun::engine::ChainStepId id, pun::engine::SceneId scene, std::uint32_t bars,
                            std::uint32_t length = ChainStep::default_length, std::uint32_t repeat = 1)
{
    ViewModel::ChainStepRow r;
    r.step.id = id;
    r.step.scene = scene;
    r.step.length = length;
    r.step.repeat = repeat;
    r.bars = bars;
    return r;
}

ViewModel::ScenesView scenes_of(std::vector<std::pair<pun::engine::SceneId, std::string>> list,
                                std::vector<std::uint32_t> bars)
{
    ViewModel::ScenesView v;
    for (std::size_t i = 0; i < list.size(); ++i) {
        ViewModel::SceneRow r;
        r.id = list[i].first;
        r.contents.name = list[i].second;
        r.contents.beats = bars[i] * 4;
        r.length_bars = bars[i];
        v.scenes.push_back(r);
    }
    return v;
}

ChainPositionEvent playing_at(pun::engine::ChainStepId id, std::uint8_t step, std::uint16_t bars, std::uint8_t bar,
                              std::uint8_t pass, std::uint8_t repeats, ChainPositionEvent::Next next_kind,
                              std::uint8_t next, std::uint8_t extra_flags = 0)
{
    ChainPositionEvent e{};
    e.step_id = id;
    e.step = step;
    e.bars = bars;
    e.bar = bar;
    e.pass = pass;
    e.repeats = repeats;
    e.next = next;
    e.flags = static_cast<std::uint8_t>(ChainPositionEvent::playing | extra_flags |
                                        (static_cast<unsigned>(next_kind) << ChainPositionEvent::next_shift));
    return e;
}

const std::string dot = "\xc2\xb7";

} // namespace

TEST_CASE("song chain: tile widths, bar cells, the map's proportions and the time", "[ui][chain]")
{
    // 24 px a bar (bars x repeat), at least 44 px, 4 px apart.
    const std::vector<std::uint32_t> spans{8, 8, 1, 0, 3};
    const auto tiles = pun::ui::layout_chain_tiles(spans);
    REQUIRE(tiles.size() == 5);
    CHECK(tiles[0] == ChainSpan{0, 192});
    CHECK(tiles[1] == ChainSpan{196, 192});
    CHECK(tiles[2] == ChainSpan{392, 44}); // 1 bar: the 44 px target
    CHECK(tiles[3] == ChainSpan{440, 44}); // a gone scene: 0 bars
    CHECK(tiles[4] == ChainSpan{488, 72});
    CHECK(pun::ui::chain_content_width(tiles) == 560);
    CHECK(pun::ui::chain_tile_at(tiles, 0) == 0u);
    CHECK(pun::ui::chain_tile_at(tiles, 193) == std::nullopt); // the gap
    CHECK(pun::ui::chain_tile_at(tiles, 400) == 2u);
    CHECK(pun::ui::chain_tile_at(tiles, 5000) == std::nullopt);

    // Bar cells: a tile's width over its cells, 2 px apart.
    const ChainSpan t{100, 192};
    CHECK(pun::ui::chain_bar_cell(t, 8, 0) == ChainSpan{100, 22});
    CHECK(pun::ui::chain_bar_cell(t, 8, 7) == ChainSpan{268, 22});
    CHECK(pun::ui::chain_bar_cell(t, 0, 0) == ChainSpan{});

    // The map: in proportion to the bars, 1 px apart with room.
    const std::vector<std::uint32_t> song{8, 8, 16};
    const auto map = pun::ui::layout_chain_map(song, 320);
    REQUIRE(map.size() == 3);
    CHECK(map[0] == ChainSpan{0, 79});
    CHECK(map[1] == ChainSpan{80, 79});
    CHECK(map[2] == ChainSpan{160, 159});
    CHECK(pun::ui::chain_map_playhead(16, 32, 320) == 160);
    CHECK(pun::ui::chain_map_playhead(40, 32, 320) == 320);
    CHECK(pun::ui::chain_map_playhead(0, 0, 320) == 0);
    CHECK(pun::ui::chain_map_step_at(map, 85) == 1u);
    CHECK(pun::ui::chain_map_step_at(map, 79) == 0u); // the gap: the nearest
    CHECK(pun::ui::chain_map_step_at(map, -20) == 0u);
    CHECK(pun::ui::chain_map_step_at(map, 900) == 2u);
    // 256 one-bar steps in 200 px: no gaps, every block at least 1 px.
    const std::vector<std::uint32_t> many(256, 1);
    const auto tight = pun::ui::layout_chain_map(many, 200);
    for (const auto& b : tight) {
        CHECK(b.w >= 1);
    }
    CHECK(tight.back().right() <= 201);
    // Every scene gone: equal blocks.
    const std::vector<std::uint32_t> gone{0, 0};
    CHECK(pun::ui::layout_chain_map(gone, 100)[1].x == 50);

    // The time: bars padded to the total's digits, and m:ss at the tempo.
    const auto time = pun::ui::chain_time_text(12, 128, pun::engine::SongTimeline(120.0), 4);
    CHECK(time.bars == "BARS 012 / 128");
    CHECK(time.clock == "0:24 / 4:16");
    CHECK(pun::ui::chain_time_text(3, 8, pun::engine::SongTimeline(90.0), 3).clock == "0:06 / 0:16");
    CHECK(pun::ui::clock_text(3664.9) == "61:04");
    CHECK(pun::ui::clock_text(-3.0) == "0:00");
    CHECK(pun::ui::chain_step_meta(8, 1) == "8 BARS");
    CHECK(pun::ui::chain_step_meta(1, 2) == "1 BAR \xc3\x97 2");
    CHECK(pun::ui::chain_step_number(0) == "01");
    CHECK(pun::ui::chain_step_number(199) == "200");
}

TEST_CASE("song chain: spans, the diamond, NOW / NEXT and the tiles' looks", "[ui][chain]")
{
    const auto scenes = scenes_of({{1, "INTRO"}, {2, "VERSE"}, {3, ""}}, {4, 8, 2});
    ViewModel::ChainView chain;
    chain.steps = {row(11, 1, 4), row(12, 2, 8, ChainStep::default_length, 2), row(13, 3, 2, 2),
                   row(14, 2, 6, 6), row(15, 9, 0)};

    // ◆: a repeat, or a length that differs from the scene's.
    CHECK_FALSE(pun::ui::chain_step_overridden(chain.steps[0], 4));
    CHECK(pun::ui::chain_step_overridden(chain.steps[1], 8));
    CHECK_FALSE(pun::ui::chain_step_overridden(chain.steps[2], 2)); // set, but the scene's own
    CHECK(pun::ui::chain_step_overridden(chain.steps[3], 8));

    // Names: the scene's; unnamed by its place; a gone one.
    CHECK(pun::ui::chain_step_name(chain, scenes, 0) == "INTRO");
    CHECK(pun::ui::chain_step_name(chain, scenes, 2) == "SCENE 03");
    CHECK(pun::ui::chain_step_name(chain, scenes, 4) == "GONE");

    // Stopped: the spans from the chain; the total their sum.
    const ChainPositionEvent stopped{};
    const auto spans = pun::ui::chain_spans(chain, stopped);
    CHECK(spans == std::vector<std::uint32_t>{4, 16, 2, 6, 0});
    CHECK(pun::ui::chain_total_bars(spans, stopped) == 28);
    CHECK(pun::ui::chain_elapsed_bars(stopped) == 0);
    auto nn = pun::ui::chain_now_next(chain, scenes, stopped);
    CHECK(nn.now == "CHAIN " + dot + " 5 STEPS");
    CHECK(nn.next == "FROM " + dot + " 01 INTRO");
    const auto head = pun::ui::chain_head_look(chain, stopped);
    CHECK_FALSE(head.playing);
    CHECK_FALSE(head.empty);

    // Playing step 2 (VERSE x2), pass 2, bar 3; its AUTO length as taken (6).
    auto p = playing_at(12, 1, 6, 2, 1, 2, ChainPositionEvent::Next::step, 2);
    p.elapsed = 12;
    p.total = 24;
    CHECK(pun::ui::chain_playing_index(chain, p) == 1u);
    CHECK(pun::ui::chain_spans(chain, p)[1] == 12);
    CHECK(pun::ui::chain_total_bars(spans, p) == 24); // the event's while playing
    CHECK(pun::ui::chain_elapsed_bars(p) == 12);
    nn = pun::ui::chain_now_next(chain, scenes, p);
    CHECK(nn.now == "NOW " + dot + " 02 VERSE");
    CHECK(nn.next == "NEXT " + dot + " 03 SCENE 03");
    CHECK(nn.glyph == pun::ui::ChainNextGlyph::step);
    auto look = pun::ui::chain_tile_look(chain, scenes, p, 1);
    CHECK(look.state == pun::ui::ChainTileState::playing);
    CHECK(look.cells == 12);
    CHECK(look.bar == 8); // pass 2, bar 3
    CHECK(look.status == "BAR 3/6 " + dot + " 2/2");
    // Issue #150: the next bar's status, made ahead; past the step's last
    // bar the chain moves on (nothing); the end of a pass goes to the next.
    CHECK(look.status_next == "BAR 4/6 " + dot + " 2/2");
    {
        auto last = p;
        last.bar = 5;
        CHECK(pun::ui::chain_tile_look(chain, scenes, last, 1).status_next.empty());
        last.pass = 0;
        CHECK(pun::ui::chain_tile_look(chain, scenes, last, 1).status == "BAR 6/6 " + dot + " 1/2");
        CHECK(pun::ui::chain_tile_look(chain, scenes, last, 1).status_next == "BAR 1/6 " + dot + " 2/2");
    }
    CHECK(look.meta == "6 BARS \xc3\x97 2");
    CHECK(look.diamond);
    CHECK(pun::ui::chain_tile_look(chain, scenes, p, 2).state == pun::ui::ChainTileState::next);
    CHECK(pun::ui::chain_tile_look(chain, scenes, p, 2).status == "NEXT");
    CHECK(pun::ui::chain_tile_look(chain, scenes, p, 0).state == pun::ui::ChainTileState::idle);
    CHECK(pun::ui::chain_tile_look(chain, scenes, p, 0).cells == 0);

    // A jump cued: the cued step pending; NEXT says CUED.
    auto cued = playing_at(12, 1, 6, 2, 1, 2, ChainPositionEvent::Next::step, 3, ChainPositionEvent::cued);
    CHECK(pun::ui::chain_cued_index(chain, cued) == 3u);
    CHECK(pun::ui::chain_next_index(chain, cued) == std::nullopt);
    CHECK(pun::ui::chain_now_next(chain, scenes, cued).next == "CUED " + dot + " 04 VERSE");
    const auto cued_look = pun::ui::chain_tile_look(chain, scenes, cued, 3);
    CHECK(cued_look.state == pun::ui::ChainTileState::cued);
    CHECK(cued_look.status == "CUED " + dot + " NEXT BAR");

    // A start cued (no step yet).
    const auto start = playing_at(0, 0, 0, 0, 0, 0, ChainPositionEvent::Next::step, 0, ChainPositionEvent::cued);
    CHECK(pun::ui::chain_now_next(chain, scenes, start).now == "STARTS ON THE BAR LINE");
    CHECK(pun::ui::chain_cued_index(chain, start) == 0u);

    // The last step: END, or LOOP.
    const auto last_end = playing_at(15, 4, 1, 0, 0, 1, ChainPositionEvent::Next::end, 0);
    nn = pun::ui::chain_now_next(chain, scenes, last_end);
    CHECK(nn.next == "NEXT " + dot + " END");
    CHECK(nn.glyph == pun::ui::ChainNextGlyph::end);
    const auto last_loop = playing_at(15, 4, 1, 0, 0, 1, ChainPositionEvent::Next::loop, 0);
    nn = pun::ui::chain_now_next(chain, scenes, last_loop);
    CHECK(nn.next == "NEXT " + dot + " LOOP");
    CHECK(nn.glyph == pun::ui::ChainNextGlyph::loop);
    CHECK(pun::ui::chain_next_index(chain, last_loop) == 0u);

    // HELD: NOW says so, NEXT is RESUME's, the tile says HELD, RESUME shows.
    const auto held = playing_at(12, 1, 6, 2, 1, 2, ChainPositionEvent::Next::step, 2, ChainPositionEvent::held);
    nn = pun::ui::chain_now_next(chain, scenes, held);
    CHECK(nn.now == "HELD " + dot + " 02 VERSE");
    CHECK(nn.held);
    CHECK(nn.next == "ON RESUME " + dot + " 03 SCENE 03");
    CHECK(pun::ui::chain_tile_look(chain, scenes, held, 1).status == "HELD");
    CHECK(pun::ui::chain_tile_look(chain, scenes, held, 1).held);
    CHECK(pun::ui::chain_head_look(chain, held).held);
    CHECK(pun::ui::chain_head_look(chain, held).playing);

    // The empty chain: the hint, ▶ CHAIN greyed.
    const ViewModel::ChainView none;
    nn = pun::ui::chain_now_next(none, scenes, stopped);
    CHECK(nn.empty);
    CHECK(nn.now == "+ CHAIN ON A SCENE ADDS IT");
    CHECK(pun::ui::chain_head_look(none, stopped).empty);
    CHECK(pun::ui::chain_spans(none, stopped).empty());
}

TEST_CASE("song chain: the line and strip layout, and scrolling to the playing step", "[ui][chain]")
{
    using pun::ui::chain::line_h;
    // 1920: the bottom row's content is 1736 wide.
    for (const int width : {1736, 1096}) {
        for (const bool held : {false, true}) {
            INFO("width " << width << " held " << held);
            const auto l = pun::ui::layout_chain_line(width, 10, held);
            CHECK(l.play.x == 0);
            CHECK(l.height.right() == width);
            CHECK(l.loop.right() + 4 == l.height.x);
            CHECK(held == !l.resume.empty());
            CHECK(l.now.x == l.play.right() + 4);
            // EXPORT (issue #160) between the step slot and LOOP.
            CHECK(l.export_.right() + 4 == l.loop.x);
            CHECK(l.step.right() + 4 == l.export_.x);
            CHECK(l.export_.w == pun::ui::chain::export_w);
            if (width == 1096 && held) {
                // At 1280 while HELD the map gives its room to NOW · NEXT.
                CHECK(l.map.empty());
                CHECK(l.now.right() + 4 == l.time.x);
                continue;
            }
            CHECK_FALSE(l.map.empty());
            CHECK(l.map.right() + 4 == l.time.x);
            CHECK(l.map.w >= pun::ui::chain::map_min_w);
            for (const auto& r : {l.play, l.now, l.map, l.time, l.loop, l.height, l.export_}) {
                CHECK(r.h == line_h);
                CHECK(r.w >= 44); // targets
            }
        }
    }
    // Narrow: no map, NOW · NEXT takes its room.
    const auto narrow = pun::ui::layout_chain_line(840, 0, true);
    CHECK(narrow.map.empty());
    CHECK(narrow.now.right() + 4 == narrow.time.x);

    // 64: the line alone, centred; 220 and 400: the line and the strip under
    // it (at 400 the strip keeps 220's height).
    const auto folded = pun::ui::layout_chain(1736, BottomHeight::folded, false);
    CHECK(folded.line.play.y == 10);
    CHECK(folded.strip.empty());
    const auto normal = pun::ui::layout_chain(1736, BottomHeight::normal, false);
    CHECK(normal.line.play.y == 8);
    CHECK(normal.strip == pun::ui::Rect{0, 60, 1736, 152});
    const auto grown = pun::ui::layout_chain(1736, BottomHeight::grown, false);
    CHECK(grown.strip == normal.strip);

    // Following: a tile out of view (or within the 48 px margin) goes a
    // quarter of the view in from the left; one in view stays; the scroll
    // stays within the content.
    const int viewport = 1000;
    const int content = 5000;
    CHECK(pun::ui::follow_chain_scroll(0, ChainSpan{1200, 192}, std::nullopt, content, viewport) == 1200 - 250);
    CHECK(pun::ui::follow_chain_scroll(0, ChainSpan{800, 192}, std::nullopt, content, viewport) == 800 - 250);
    CHECK(pun::ui::follow_chain_scroll(400, ChainSpan{600, 192}, std::nullopt, content, viewport) == 400);
    CHECK(pun::ui::follow_chain_scroll(2000, ChainSpan{600, 192}, std::nullopt, content, viewport) == 600 - 250);
    CHECK(pun::ui::follow_chain_scroll(0, ChainSpan{4900, 100}, std::nullopt, content, viewport) == 4000);
    // A tile nearly as wide as the view: it fits, its right edge within the margin.
    CHECK(pun::ui::follow_chain_scroll(0, ChainSpan{2000, 880}, std::nullopt, content, viewport) == 2000 - 72);
    // A tile wider than the view: its playing bar cell.
    CHECK(pun::ui::follow_chain_scroll(0, ChainSpan{100, 3000}, ChainSpan{1500, 22}, content, viewport) == 1500 - 250);
    CHECK(pun::ui::follow_chain_scroll(1200, ChainSpan{100, 3000}, ChainSpan{1500, 22}, content, viewport) == 1200);
    CHECK(pun::ui::clamp_chain_scroll(-50, content, viewport) == 0);
    CHECK(pun::ui::clamp_chain_scroll(9000, content, viewport) == 4000);
    CHECK(pun::ui::clamp_chain_scroll(300, 800, viewport) == 0); // shorter than the view

    // A hand scroll holds the following until the next step starts.
    pun::ui::ChainFollow follow;
    auto p = playing_at(5, 0, 4, 0, 0, 1, ChainPositionEvent::Next::step, 1);
    CHECK(follow.update(p));
    CHECK(follow.update(p));
    follow.hand_scrolled();
    CHECK_FALSE(follow.update(p));
    p.bar = 1;
    CHECK_FALSE(follow.update(p));
    p.step_id = 6;
    CHECK(follow.update(p));
    CHECK_FALSE(follow.held());
}

TEST_CASE("song chain: the view model's chain against a rendering engine, and the demo", "[ui][chain]")
{
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    ViewModel model(engine, [&](const Command& c) { return engine.push_command(c); });
    std::vector<float> buffer(512);
    double now = 0.0;
    std::uint32_t dirty = 0;
    const auto frame = [&] {
        float* out = buffer.data();
        engine.render(&out, 1, 512);
        now += 512 / 48.0;
        dirty = model.update(now);
    };
    frame();
    CHECK(model.chain().empty());

    pun::engine::SceneContents a;
    a.name = "INTRO";
    a.beats = 8;
    const auto intro = model.create_scene(a);
    pun::engine::SceneContents b;
    b.name = "DROP";
    b.beats = 16;
    const auto drop = model.create_scene(b);
    REQUIRE(model.append_chain_step(intro));
    REQUIRE(model.append_chain_step(drop, 1, 3));
    frame();
    REQUIRE(model.chain().steps.size() == 2);
    CHECK(model.chain().steps[0].bars == 2);
    CHECK(model.chain().steps[1].bars == 1);
    CHECK(model.chain().steps[1].step.repeat == 3);
    // A scene's new length reaches its step.
    auto edited = a;
    edited.beats = 32;
    (void)model.edit_scene(intro, edited);
    frame();
    CHECK((dirty & pun::ui::dirty_chain) != 0);
    CHECK(model.chain().steps[0].bars == 8);
    frame();
    CHECK((dirty & pun::ui::dirty_chain) == 0); // nothing moved

    // LOOP, then ▶ CHAIN: the chain_position events reach the view state.
    CHECK(model.set_chain_loop(true));
    CHECK(model.chain().loop);
    REQUIRE(model.play_chain(0));
    // Off a bar line: it starts with the transport on the next one.
    for (int k = 0; k < 400 && !pun::ui::chain_playing_index(model.chain(), model.state().chain); ++k) {
        frame();
    }
    const auto& p = model.state().chain;
    CHECK(p.is_playing());
    CHECK(pun::ui::chain_playing_index(model.chain(), p) == 0u);
    CHECK(p.total == 11);
    CHECK(pun::ui::chain_now_next(model.chain(), model.scenes(), p).now == "NOW " + dot + " 01 INTRO");
    // STOP stops the chain.
    REQUIRE(model.stop());
    for (int k = 0; k < 4; ++k) {
        frame();
    }
    CHECK_FALSE(model.state().chain.is_playing());

    // The demo: 40 steps, a valid position that moves with the clock.
    const auto demo = pun::ui::parse_chain_demo("playing");
    REQUIRE(demo);
    CHECK(pun::ui::parse_chain_demo("nope") == std::nullopt);
    for (const auto* name : {"held", "cued", "stopped", "empty", "loop", "scrolled"}) {
        CHECK(pun::ui::parse_chain_demo(name));
    }
    pun::engine::Engine demo_engine;
    demo_engine.prepare(48000.0, 512);
    ViewModel demo_model(demo_engine, [&](const Command& c) { return demo_engine.push_command(c); });
    std::vector<pun::engine::SceneId> ids;
    for (int i = 0; i < 9; ++i) {
        pun::engine::SceneContents s;
        s.name = "S" + std::to_string(i);
        s.beats = (static_cast<std::uint32_t>(1 + i % 4)) * 4;
        ids.push_back(demo_model.create_scene(s));
    }
    pun::ui::demo_chain_setup(demo_model, ids, *demo);
    (void)demo_model.update(0.0);
    REQUIRE(demo_model.chain().steps.size() == 40);
    pun::ui::ViewState state;
    pun::ui::demo_chain_state(state, demo_model.chain(), *demo, 0.0);
    CHECK(state.chain.is_playing());
    const auto at0 = pun::ui::chain_playing_index(demo_model.chain(), state.chain);
    REQUIRE(at0);
    pun::ui::demo_chain_state(state, demo_model.chain(), *demo, 60000.0);
    CHECK(state.chain.elapsed != 0);
    CHECK(pun::ui::chain_playing_index(demo_model.chain(), state.chain));
    pun::ui::demo_chain_state(state, demo_model.chain(), *pun::ui::parse_chain_demo("stopped"), 0.0);
    CHECK_FALSE(state.chain.is_playing());
}

// ---------------------------------------------------------------------------
// Editing at 400 (issue #147)

TEST_CASE("song chain at 400: the edit strip and the picker's layout", "[ui][chain]")
{
    using pun::ui::Rect;
    using pun::ui::chain::line_h;
    const auto overlaps = [](const Rect& a, const Rect& b) {
        return !a.empty() && !b.empty() && a.x < b.right() && b.x < a.right() && a.y < b.bottom() && b.y < a.bottom();
    };
    // The edit strip: one line under 220's tiles, every part a target, in
    // order; the scene 160..300 wide; the info line what is left (none at
    // 1096, the 1280 window's content).
    for (const int width : {1736, 1096}) {
        INFO("width " << width);
        const auto e = pun::ui::layout_chain_edit(width);
        const std::vector<Rect> parts{e.move_left,   e.move_right, e.scene, e.len_minus, e.len, e.len_plus,
                                      e.len_default, e.rep_minus,  e.rep,   e.rep_plus,  e.dup, e.del};
        for (std::size_t i = 0; i < parts.size(); ++i) {
            INFO(i);
            CHECK(parts[i].w >= 44);
            CHECK(parts[i].h == line_h);
            CHECK(parts[i].y == 220);
            CHECK(parts[i].right() <= width);
            if (i > 0) {
                CHECK(parts[i].x == parts[i - 1].right() + 4);
            }
            for (std::size_t j = i + 1; j < parts.size(); ++j) {
                CHECK_FALSE(overlaps(parts[i], parts[j]));
            }
            CHECK_FALSE(overlaps(parts[i], e.info));
        }
        CHECK(e.del.w == 88); // the two-step delete
        CHECK(e.hint == Rect{0, 220, width, line_h});
        // Under the tiles (60..212) and within 400.
        CHECK(e.scene.bottom() <= 400);
        CHECK(pun::ui::layout_chain(width, BottomHeight::grown, false).strip.bottom() <= e.scene.y);
    }
    CHECK(pun::ui::layout_chain_edit(1736).scene.w == 300);
    CHECK(pun::ui::layout_chain_edit(1736).info.right() == 1736);
    CHECK(pun::ui::layout_chain_edit(1736).info.w >= pun::ui::chain::info_min_w);
    CHECK(pun::ui::layout_chain_edit(1096).scene.w == 208);
    CHECK(pun::ui::layout_chain_edit(1096).info.empty());

    // The picker: the label, then the scenes 152 px wide on two lines;
    // paged (prev / next under the label) when they don't fit.
    const auto nine = pun::ui::layout_chain_picker(1736, 9, 0);
    CHECK(nine.label == Rect{0, 272, 136, line_h});
    CHECK(nine.pages == 1);
    CHECK(nine.prev.empty());
    CHECK(nine.next.empty());
    REQUIRE(nine.tiles.size() == 9);
    CHECK(nine.per_page == 20);
    CHECK(nine.tiles[0] == Rect{140, 272, 152, line_h});
    CHECK(nine.tiles[8].right() <= 1736);
    for (const auto& t : nine.tiles) {
        CHECK(t.y == 272);
    }
    const auto many = pun::ui::layout_chain_picker(1736, 30, 1);
    CHECK(many.pages == 2);
    CHECK(many.page == 1);
    CHECK(many.first == 20);
    REQUIRE(many.tiles.size() == 10);
    CHECK_FALSE(many.prev.empty());
    CHECK_FALSE(many.next.empty());
    CHECK(many.prev.y == 320);
    CHECK(many.next.right() == 136);
    CHECK(pun::ui::layout_chain_picker(1736, 30, 0).tiles[10].y == 320); // the second line
    CHECK(pun::ui::layout_chain_picker(1736, 30, 0).tiles[19].bottom() <= 400);
    CHECK(pun::ui::layout_chain_picker(1736, 30, 7).page == 1); // clamped
    const auto small = pun::ui::layout_chain_picker(1096, 30, 0);
    CHECK(small.per_page == 12);
    CHECK(small.pages == 3);
    CHECK(small.tiles.back().right() <= 1096);
    CHECK(pun::ui::layout_chain_picker(1096, 0, 0).tiles.empty());
}

TEST_CASE("song chain at 400: selection, the picker, values, the edit strip's texts, heights, IN CHAIN and undo focus",
          "[ui][chain]")
{
    using pun::ui::ChainPickerMode;
    const std::string times = "\xc3\x97";
    ViewModel::ChainView chain;
    chain.steps = {row(11, 1, 2), row(12, 2, 4, ChainStep::default_length, 2), row(13, 1, 2, 1)};
    const auto scenes = scenes_of({{1, "INTRO"}, {2, "VERSE"}}, {2, 4});

    // Selection: a tap selects, a tap on the selected step deselects; it
    // follows its step by id; a step gone gives way to the one at its place.
    pun::ui::ChainSelection sel;
    CHECK_FALSE(sel.index(chain));
    sel.tap(chain, 1);
    CHECK(sel.index(chain) == 1u);
    CHECK(sel.id() == 12u);
    sel.tap(chain, 1);
    CHECK_FALSE(sel.index(chain));
    sel.tap(chain, 2);
    sel.tap(chain, 0); // another step: selects it
    CHECK(sel.index(chain) == 0u);
    sel.select(chain, 7); // past the end: none
    CHECK_FALSE(sel.index(chain));
    sel.select(chain, 2);
    auto moved = chain;
    std::swap(moved.steps[0], moved.steps[2]); // step 13 moved first
    sel.follow(moved);
    CHECK(sel.index(moved) == 0u);
    auto gone = moved;
    gone.steps.erase(gone.steps.begin()); // 13 deleted: 12 is at its place
    sel.follow(gone);
    CHECK(sel.index(gone) == 0u);
    CHECK(sel.id() == 12u);
    sel.select(gone, 1);
    gone.steps.pop_back(); // the last deleted: the new last
    sel.follow(gone);
    CHECK(sel.index(gone) == 0u);
    gone.steps.clear();
    sel.follow(gone);
    CHECK_FALSE(sel.index(gone));
    CHECK(sel.id() == pun::engine::no_chain_step);

    // The picker's label and where + SCENE goes.
    CHECK(pun::ui::chain_picker_label(ChainPickerMode::add, std::nullopt) ==
          pun::ui::ChainPickerLabel{"+ SCENE", "AT END"});
    CHECK(pun::ui::chain_picker_label(ChainPickerMode::add, 2) == pun::ui::ChainPickerLabel{"+ SCENE", "AFTER 03"});
    CHECK(pun::ui::chain_picker_label(ChainPickerMode::scene, 2) == pun::ui::ChainPickerLabel{"SCENE OF", "STEP 03"});
    CHECK(pun::ui::chain_picker_label(ChainPickerMode::scene, std::nullopt).top == "+ SCENE");
    CHECK(pun::ui::chain_insert_at(chain, std::nullopt) == 3);
    CHECK(pun::ui::chain_insert_at(chain, 1) == 2);
    CHECK(pun::ui::chain_insert_at(chain, 9) == 3);

    // - / + from the bars now (DEFAULT: the scene's), clamped; drags in
    // whole steps towards zero.
    CHECK(pun::ui::chain_length_after(chain.steps[1], -1) == 3);
    CHECK(pun::ui::chain_length_after(chain.steps[1], 1) == 5);
    CHECK(pun::ui::chain_length_after(chain.steps[2], -1) == 1);
    CHECK(pun::ui::chain_length_after(row(1, 1, 256, 256), 1) == 256);
    CHECK(pun::ui::chain_repeat_after(chain.steps[1], 1) == 3);
    CHECK(pun::ui::chain_repeat_after(chain.steps[0], -1) == 1);
    CHECK(pun::ui::chain_repeat_after(row(1, 1, 2, 0, 16), 1) == 16);
    CHECK(pun::ui::chain_drag_steps(47.0f, 24) == 1);
    CHECK(pun::ui::chain_drag_steps(23.0f, 24) == 0);
    CHECK(pun::ui::chain_drag_steps(-50.0f, 24) == -2);
    CHECK(pun::ui::chain_drag_steps(100.0f, 0) == 0);

    // The edit strip's texts.
    const auto none = pun::ui::chain_edit_look(chain, scenes, std::nullopt);
    CHECK_FALSE(none.shown);
    CHECK(none.hint == "TAP A STEP TO EDIT IT " + dot + " A SCENE BELOW GOES AT THE END");
    const auto empty = pun::ui::chain_edit_look(ViewModel::ChainView{}, scenes, 0);
    CHECK_FALSE(empty.shown);
    CHECK(empty.hint == "THE CHAIN IS EMPTY " + dot + " TAP A SCENE BELOW TO ADD IT");
    const auto two = pun::ui::chain_edit_look(chain, scenes, 1);
    CHECK(two.shown);
    CHECK(two.scene == "02 " + dot + " VERSE");
    CHECK(two.len == "LEN 4");
    CHECK(two.len_default);
    CHECK(two.rep == times + "2");
    CHECK(two.info == "STEP 02 / 03 " + dot + " FROM BAR 003 " + dot + " 8 BARS");
    CHECK_FALSE(two.first);
    CHECK_FALSE(two.last);
    CHECK_FALSE(two.rep_min);
    const auto last = pun::ui::chain_edit_look(chain, scenes, 2);
    CHECK(last.last);
    CHECK(last.len == "LEN 1");
    CHECK_FALSE(last.len_default);
    CHECK(last.len_min);
    CHECK(last.rep_min);
    CHECK(last.info == "STEP 03 / 03 " + dot + " FROM BAR 011 " + dot + " 2 BARS"); // its row's bars (2)
    CHECK(pun::ui::chain_edit_look(chain, scenes, 0).first);

    // The heights: + CHAIN, + STEP and a long press grow it to 400; ▶ CHAIN
    // folds it to 64.
    using pun::ui::ChainHeightCause;
    for (const auto h : {BottomHeight::folded, BottomHeight::normal, BottomHeight::grown}) {
        CHECK(pun::ui::chain_height_after(ChainHeightCause::add_chain, h) == BottomHeight::grown);
        CHECK(pun::ui::chain_height_after(ChainHeightCause::add_step, h) == BottomHeight::grown);
        CHECK(pun::ui::chain_height_after(ChainHeightCause::long_press, h) == BottomHeight::grown);
        CHECK(pun::ui::chain_height_after(ChainHeightCause::play_chain, h) == BottomHeight::folded);
    }

    // IN CHAIN ×N.
    CHECK(pun::ui::chain_uses(chain, 1) == 2);
    CHECK(pun::ui::chain_uses(chain, 3) == 0);
    CHECK(pun::ui::in_chain_text(2) == "IN CHAIN " + times + "2");
    CHECK(pun::ui::in_chain_text(0).empty());

    // The undo focus: the side touched last; the scenes' to begin with.
    pun::ui::ScenesUndoFocus focus;
    CHECK(focus.target() == pun::ui::UndoSide::scene);
    focus.touched(pun::ui::UndoSide::chain);
    CHECK(focus.target() == pun::ui::UndoSide::chain);
    focus.touched(pun::ui::UndoSide::scene);
    CHECK(focus.target() == pun::ui::UndoSide::scene);
    focus.touched(pun::ui::UndoSide::chain);
    focus.reset();
    CHECK(focus.target() == pun::ui::UndoSide::scene);

    // The edit demo selects step 6.
    const auto demo = pun::ui::parse_chain_demo("edit");
    REQUIRE(demo);
    CHECK(demo->select == 5);
    CHECK(demo->playing);
}

TEST_CASE("song chain at 400: the view model's edits, a drag as one undo step, undo and redo", "[ui][chain]")
{
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    ViewModel model(engine, [&](const Command& c) { return engine.push_command(c); });
    (void)model.update(0.0);
    pun::engine::SceneContents a;
    a.name = "INTRO";
    a.beats = 8;
    const auto intro = model.create_scene(a);
    pun::engine::SceneContents b;
    b.name = "DROP";
    b.beats = 16;
    const auto drop = model.create_scene(b);

    // Each edit shows in chain() at once.
    REQUIRE(model.append_chain_step(intro));
    REQUIRE(model.append_chain_step(drop));
    const auto ins = model.insert_chain_step(1, drop);
    REQUIRE(ins);
    CHECK(ins.index == 1);
    REQUIRE(model.chain().steps.size() == 3);
    const auto first_id = model.chain().steps[0].step.id;
    REQUIRE(model.move_chain_step(0, 1));
    CHECK(model.chain().steps[1].step.id == first_id);
    REQUIRE(model.set_chain_step_scene(1, drop));
    CHECK(model.chain().steps[1].step.scene == drop);
    CHECK(model.chain().steps[1].bars == 4);
    REQUIRE(model.set_chain_step_repeat(1, 3));
    CHECK(model.chain().steps[1].step.repeat == 3);
    const auto dup = model.duplicate_chain_step(1);
    REQUIRE(dup);
    CHECK(dup.index == 2);
    CHECK(model.chain().steps.size() == 4);
    REQUIRE(model.delete_chain_step(2));
    CHECK(model.chain().steps.size() == 3);

    // A drag: three changes, one undo step.
    const auto steps_before = engine.chain_history().undo_count();
    REQUIRE(model.set_chain_step_length(1, 5, false));
    REQUIRE(model.set_chain_step_length(1, 6, true));
    REQUIRE(model.set_chain_step_length(1, 7, true));
    CHECK(engine.chain_history().undo_count() == steps_before + 1);
    CHECK(model.chain().steps[1].bars == 7);
    REQUIRE(model.undo_chain());
    CHECK(model.chain().steps[1].step.scene_length()); // back to DEFAULT, as before the drag
    CHECK(model.chain().steps[1].bars == 4);
    REQUIRE(model.redo_chain());
    CHECK(model.chain().steps[1].bars == 7);
    REQUIRE(model.set_chain_step_length(1, ChainStep::default_length));
    CHECK(model.chain().steps[1].step.scene_length());
    // Undo all the way; then nothing.
    while (model.undo_chain()) {
    }
    CHECK(model.chain().empty());
    CHECK(model.undo_chain().status == pun::engine::ChainEditStatus::nothing);
}

TEST_CASE("song chain: the learn actions' names, the mapping file, the learn targets (issue #149)", "[ui][chain]")
{
    using pun::ui::ChainAction;
    std::vector<std::string> names;
    for (std::size_t i = 0; i < pun::ui::chain_action_count; ++i) {
        const auto a = static_cast<ChainAction>(i);
        REQUIRE(pun::ui::parse_chain_action(pun::ui::chain_action_name(a)) == a);
        names.emplace_back(pun::ui::chain_action_name(a));
    }
    CHECK(names == std::vector<std::string>{"chain_play", "chain_stop", "chain_resume", "chain_loop", "chain_next",
                                            "chain_previous", "chain_play_from_sel", "chain_export", "chain_render"});
    CHECK_FALSE(pun::ui::parse_chain_action("chain_"));
    CHECK_FALSE(pun::ui::parse_chain_action("play"));
    CHECK_FALSE(pun::ui::parse_chain_action("chain_play_"));
    // No other part's action takes them.
    for (const auto& n : names) {
        CHECK_FALSE(pun::ui::parse_scene_action(n));
        CHECK_FALSE(pun::ui::parse_tab_action(n));
    }

    // Learned, they save and load with the mapping file.
    auto m = pun::engine::default_mapping();
    for (std::size_t i = 0; i < names.size(); ++i) {
        m = pun::ui::learn_binding(m, "midi:ch1:note:" + std::to_string(40 + i), names[i]);
    }
    const auto back = pun::platform::mapping_from_json(pun::platform::mapping_to_json(m));
    REQUIRE(back.mapping.has_value());
    CHECK(*back.mapping == m);
    for (std::size_t i = 0; i < names.size(); ++i) {
        CHECK(pun::ui::learned_tag(*back.mapping, names[i]) == "N" + std::to_string(40 + i));
    }

    // The targets: a layout for learn shows RESUME; ▶ / ■ and PREV / NEXT
    // split their parts; ▶ FROM SEL only at 400.
    for (const auto h : {BottomHeight::folded, BottomHeight::normal, BottomHeight::grown}) {
        const auto layout = pun::ui::layout_chain(1920, h, true);
        const auto hits = pun::ui::chain_learn_hits(layout, h == BottomHeight::grown);
        REQUIRE(hits.size() == (h == BottomHeight::grown ? 8u : 7u)); // EXPORT (issue #160)
        const auto& l = layout.line;
        CHECK(hits[0].action == ChainAction::play);
        CHECK(hits[1].action == ChainAction::stop);
        CHECK(hits[0].rect.x == l.play.x);
        CHECK(hits[0].rect.w + hits[1].rect.w == l.play.w);
        CHECK(hits[2].action == ChainAction::previous);
        CHECK(hits[3].action == ChainAction::next);
        CHECK(hits[3].rect.right() == l.now.right());
        CHECK(hits[4].action == ChainAction::resume);
        CHECK(hits[4].rect == l.resume);
        CHECK(hits.back().action == ChainAction::loop);
        CHECK(hits[hits.size() - 2].action == ChainAction::export_panel);
        CHECK(hits[hits.size() - 2].rect == l.export_);
        for (const auto& hit : hits) {
            CHECK(hit.rect.w >= 44); // targets
            CHECK(hit.rect.h == pun::ui::chain::line_h);
        }
    }
}

TEST_CASE("song chain: a learned control performs the action through the view model (issue #149)", "[ui][chain]")
{
    using pun::ui::ChainAction;
    using pun::ui::ChainPerformed;
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    ViewModel model(engine, [&](const Command& c) { return engine.push_command(c); });
    std::vector<float> buffer(512);
    double now = 0.0;
    const auto frame = [&] {
        float* out = buffer.data();
        engine.render(&out, 1, 512);
        now += 512 / 48.0;
        (void)model.update(now);
    };
    const auto run_until = [&](auto&& done) {
        for (int k = 0; k < 800 && !done(); ++k) {
            frame();
        }
        return done();
    };
    const auto perform = [&](ChainAction a, std::optional<std::size_t> sel = std::nullopt) {
        return pun::ui::perform_chain_action(model, a, true, sel);
    };
    const auto playing = [&] { return pun::ui::chain_playing_index(model.chain(), model.state().chain); };
    frame();

    // The empty chain: ▶ CHAIN does nothing.
    CHECK(perform(ChainAction::play) == ChainPerformed::empty);

    std::vector<pun::engine::SceneId> scenes;
    for (const auto* name : {"A", "B", "C"}) {
        pun::engine::SceneContents s;
        s.name = name;
        s.beats = 16;
        scenes.push_back(model.create_scene(s));
        REQUIRE(model.append_chain_step(scenes.back()));
    }
    frame();
    REQUIRE(model.chain().steps.size() == 3);

    // A release does nothing.
    CHECK(pun::ui::perform_chain_action(model, ChainAction::loop, false, std::nullopt) == ChainPerformed::ignored);
    // LOOP toggles.
    CHECK(perform(ChainAction::loop) == ChainPerformed::done);
    frame();
    CHECK(model.chain().loop);
    CHECK(perform(ChainAction::loop) == ChainPerformed::done);
    frame();
    CHECK_FALSE(model.chain().loop);

    // ▶ CHAIN plays from step 1; NEXT and PREV jump on the next bar line.
    CHECK(perform(ChainAction::play) == ChainPerformed::done);
    REQUIRE(run_until([&] { return playing() == 0u; }));
    CHECK(perform(ChainAction::next) == ChainPerformed::done);
    REQUIRE(run_until([&] { return playing() == 1u; }));
    CHECK(perform(ChainAction::previous) == ChainPerformed::done);
    REQUIRE(run_until([&] { return playing() == 0u; }));
    // ▶ CHAIN while it plays is ■, as its tap.
    CHECK(perform(ChainAction::play) == ChainPerformed::done);
    REQUIRE(run_until([&] { return !model.state().chain.is_playing(); }));

    // ▶ FROM SEL: needs a selected step.
    CHECK(perform(ChainAction::play_from_sel) == ChainPerformed::no_selection);
    CHECK(perform(ChainAction::play_from_sel, 7) == ChainPerformed::no_selection);
    CHECK(perform(ChainAction::play_from_sel, 2) == ChainPerformed::done);
    REQUIRE(run_until([&] { return playing() == 2u; }));
    // ■: the transport's STOP.
    CHECK(perform(ChainAction::stop) == ChainPerformed::done);
    REQUIRE(run_until([&] { return !model.state().chain.is_playing(); }));
    CHECK_FALSE(model.state().transport.playing);
}
