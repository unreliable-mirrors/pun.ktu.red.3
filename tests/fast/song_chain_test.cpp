// The SONG CHAIN strip's plain part (issue #146; ADR 0170, 0171): tile
// widths and the bar cells, ◆, the map's proportions and playhead, the time
// and NOW · NEXT texts, the line's layout at 64 / 220 / 400, scrolling to
// keep the playing step in view, the tiles' looks, the view model's chain
// against a rendering engine, and the demo.

#include <pun/engine/engine.hpp>
#include <pun/ui/song_chain.hpp>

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
        r.contents.bars = bars[i];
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
    const auto time = pun::ui::chain_time_text(12, 128, 120.0, 4);
    CHECK(time.bars == "BARS 012 / 128");
    CHECK(time.clock == "0:24 / 4:16");
    CHECK(pun::ui::chain_time_text(3, 8, 90.0, 3).clock == "0:06 / 0:16");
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
            CHECK_FALSE(l.map.empty());
            CHECK(l.map.right() + 4 == l.time.x);
            CHECK(l.map.w >= pun::ui::chain::map_min_w);
            for (const auto& r : {l.play, l.now, l.map, l.time, l.loop, l.height}) {
                CHECK(r.h == line_h);
                CHECK(r.w >= 44); // targets
            }
        }
    }
    // Narrow: no map, NOW · NEXT takes its room.
    const auto narrow = pun::ui::layout_chain_line(700, 0, true);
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
    a.bars = 2;
    const auto intro = model.create_scene(a);
    pun::engine::SceneContents b;
    b.name = "DROP";
    b.bars = 4;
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
    edited.bars = 8;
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
        s.bars = static_cast<std::uint32_t>(1 + i % 4);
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
