// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// SCENE in the modulator editor (issue #259, ADR 0303), the plain part: the
// type square and its controls (Default, Smooth), the editor's layout at
// 1280 / 1920 for 220 / 400, the grid's geometry (DEFAULT first, then the
// scenes of a page), the page following the current scene, the painter
// (press, drag, double-click unset) through an engine, the learn names and
// value actions, the panel knobs (the bars in view), a type change dropping
// the values, the current scene from a rendered launch and the tile's line,
// the demo.

#include <pun/engine/clip.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/scene.hpp>
#include <pun/ui/assign_mode.hpp>
#include <pun/ui/modulators.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <functional>
#include <string>
#include <vector>

using Catch::Approx;
using pun::engine::ModType;
using pun::engine::SceneId;
using pun::engine::SceneModSetting;
using pun::ui::BottomHeight;
using pun::ui::ModAction;
using pun::ui::ModCtl;
using pun::ui::Rect;

namespace {

bool overlaps(const Rect& a, const Rect& b)
{
    return a.x < b.right() && b.x < a.right() && a.y < b.bottom() && b.y < a.bottom();
}

bool inside(const Rect& inner, const Rect& outer)
{
    return inner.x >= outer.x && inner.y >= outer.y && inner.right() <= outer.right() && inner.bottom() <= outer.bottom();
}

constexpr std::size_t at(SceneModSetting s)
{
    return static_cast<std::size_t>(s);
}

pun::engine::SceneContents named(const std::string& name)
{
    pun::engine::SceneContents c;
    c.name = name;
    return c;
}

} // namespace

TEST_CASE("scene modulator editor: the layout, the grid's geometry and the page", "[ui][modulators][scene]")
{
    using namespace pun::ui;
    // The editor: one 96 px column (PAGE on top, Smooth below) and the grid
    // beside it; the header as for every type, seven squares.
    for (const int width : {1096, 1736}) {
        for (const auto h : {BottomHeight::normal, BottomHeight::grown}) {
            INFO("width " << width << " height " << static_cast<int>(h));
            const auto L = layout_modulators(width, h, 0);
            const auto E = layout_mod_editor(L.editor, h, ModType::scene);
            CHECK(E.columns == 1);
            CHECK(E.types == L.ed.types);
            CHECK(E.types.size() == 7);
            for (const auto& t : E.types) {
                CHECK(t.w >= 44); // a target
                CHECK(inside(t, E.area));
                CHECK(t.right() <= E.clear.x);
            }
            REQUIRE_FALSE(E.grid.empty());
            CHECK(E.choice[0].w == mods::scene_ctl_w);
            CHECK(E.choice[0].h - 18 >= 44); // PAGE: its halves 44 px targets
            CHECK((E.choice[0].w - 6) / 2 >= 44);
            CHECK(E.knob[0].h - 18 >= 44);   // Smooth
            CHECK(E.choice[1].empty());
            CHECK(E.grid.x > E.controls.right());
            CHECK(E.grid.w >= mods::scene_grid_min_w);
            CHECK(E.grid.w <= mods::scene_grid_max_w);
            std::vector<Rect> parts{E.controls, E.grid};
            if (!E.scope.empty()) {
                parts.push_back(E.scope);
            }
            if (!E.targets.empty()) {
                parts.push_back(E.targets);
            }
            for (std::size_t i = 0; i < parts.size(); ++i) {
                CHECK(inside(parts[i], E.area));
                for (std::size_t j = i + 1; j < parts.size(); ++j) {
                    CHECK_FALSE(overlaps(parts[i], parts[j]));
                }
            }
            // The grid's bars: each a 44 px target, in the grid, apart.
            const auto G = layout_scene_grid(E.grid, 40);
            CHECK(G.fit >= 8);
            CHECK(G.count == G.fit);
            for (std::size_t i = 0; i < G.count; ++i) {
                CHECK(G.bar[i].w >= mods::scene_bar_min_w);
                CHECK(G.bar[i].h >= 100);
                CHECK(inside(G.bar[i], G.bars));
                CHECK(inside(G.name[i], G.names));
                if (i > 0) {
                    CHECK(G.bar[i].x > G.bar[i - 1].right());
                }
            }
        }
    }
    {
        // 1280 x 220: no scope, 388 px: DEFAULT and 7 scenes. 1920: the
        // scope 120, 612 px (DEFAULT and 11), the list 280 beside.
        const auto n = layout_mod_editor(layout_modulators(1096, BottomHeight::normal, 0).editor, BottomHeight::normal,
                                         ModType::scene);
        CHECK(n.scope.empty());
        CHECK(n.grid.w == 388);
        CHECK(n.grid.h == mods::controls_h);
        CHECK(n.targets.empty());
        CHECK(layout_scene_grid(n.grid, 10).fit == 8);
        const auto w = layout_mod_editor(layout_modulators(1736, BottomHeight::normal, 0).editor, BottomHeight::normal,
                                         ModType::scene);
        CHECK(w.scope.w == 120);
        CHECK(w.grid.w == 612);
        CHECK(w.targets.w == mods::targets_step_w);
        CHECK(layout_scene_grid(w.grid, 20).fit == 12);
        const auto wg = layout_mod_editor(layout_modulators(1736, BottomHeight::grown, 0).editor, BottomHeight::grown,
                                          ModType::scene);
        CHECK(wg.grid.bottom() == wg.area.bottom());
        // STEP's layout is as before.
        const auto st = layout_mod_editor(w.area, BottomHeight::normal, ModType::step);
        CHECK(st.grid.w == 542);
        CHECK(st.columns == 2);
    }

    // The grid: the label line, the bars, the names under them; DEFAULT and
    // the scenes from the left, as wide as the width over what fits.
    const Rect area{100, 50, 388, 160};
    const auto g = layout_scene_grid(area, 3);
    CHECK(g.label == Rect{100, 50, 388, mods::step_label_h});
    CHECK(g.bars == Rect{100, 68, 388, 160 - 18 - mods::scene_names_h});
    CHECK(g.names == Rect{100, g.bars.bottom(), 388, mods::scene_names_h});
    CHECK(g.fit == 8);
    CHECK(scene_page_size(g) == 7);
    CHECK(g.count == 4);
    CHECK(g.bar[0] == Rect{100, 68, 45, g.bars.h});
    CHECK(g.bar[1].x == 149);
    CHECK(g.name[3].x == g.bar[3].x);
    CHECK(g.bar[4].empty());
    CHECK(layout_scene_grid(area, 0).count == 1); // DEFAULT alone
    CHECK(layout_scene_grid(area, 30).count == 8);
    CHECK(layout_scene_grid({0, 0, 40, 160}, 3).count == 0);
    CHECK(layout_scene_grid({0, 0, 2000, 400}, 40).fit == mods::scene_bars_max);
    CHECK(layout_scene_grid({0, 0, 2000, 400}, 2).bar[0].w == mods::scene_bar_max_w);
    // The bar under x: a gap is the bar left of it; past the last bar none
    // (a drag: clamped).
    CHECK(scene_bar_at(g, 100) == 0);
    CHECK(scene_bar_at(g, 146) == 0); // the gap
    CHECK(scene_bar_at(g, 149) == 1);
    CHECK(scene_bar_at(g, g.bar[3].right() - 1) == 3);
    CHECK(scene_bar_at(g, g.bar[3].right() + 10) == -1);
    CHECK(scene_bar_at(g, g.bar[3].right() + 10, true) == 3);
    CHECK(scene_bar_at(g, 20) == -1);
    CHECK(scene_bar_at(g, 20, true) == 0);
    CHECK(scene_value_at(g, g.bars.y) == 1.0f);
    CHECK(scene_value_at(g, g.bars.bottom() - 1) == 0.0f);
    CHECK(scene_value_at(g, g.label.y) == 1.0f);
    CHECK(scene_value_at(g, area.bottom() + 20) == 0.0f);

    // The page: 7 a page of 10; PAGE turns, stops at the ends; the current
    // scene turns it to its page when it changes, not after.
    ModulatorsUi ui;
    ui.set_scene_per_page(7);
    CHECK(ui.scene_first() == 0);
    CHECK(ui.scenes_shown(10) == 7);
    CHECK_FALSE(ui.page_scenes(-1, 10));
    CHECK(ui.page_scenes(1, 10));
    CHECK(ui.scene_first() == 7);
    CHECK(ui.scenes_shown(10) == 3);
    CHECK_FALSE(ui.page_scenes(1, 10));
    CHECK(ui.page_scenes(-1, 10));
    CHECK(ui.scene_first() == 0);
    ui.follow_scene(5, 8, 10); // the current scene is the 9th
    CHECK(ui.scene_first() == 7);
    CHECK(ui.page_scenes(-1, 10)); // paged away by hand: it stays
    ui.follow_scene(5, 8, 10);
    CHECK(ui.scene_first() == 0);
    ui.follow_scene(6, 2, 10); // another current scene, on the page shown
    CHECK(ui.scene_first() == 0);
    ui.follow_scene(7, 9, 10);
    CHECK(ui.scene_first() == 7);
    ui.follow_scene(7, 3, 5); // scenes went: the page kept in range
    CHECK(ui.scene_first() == 0);
    ui.follow_scene(pun::engine::no_scene, std::nullopt, 10);
    CHECK(ui.scene_first() == 0);
    // A new page size follows the current scene again.
    ui.follow_scene(8, 9, 10);
    CHECK(ui.scene_first() == 7);
    CHECK(ui.page_scenes(-1, 10));
    ui.set_scene_per_page(4);
    ui.follow_scene(8, 9, 10);
    CHECK(ui.scene_first() == 8);
    CHECK(ui.scenes_shown(10) == 2);
    CHECK(ui.scenes_shown(3) == 0);
}

TEST_CASE("scene modulator editor: values, the painter, learn and the panel through an engine",
          "[ui][modulators][scene]")
{
    using namespace pun::ui;
    pun::engine::Engine engine;
    engine.prepare(48000.0, 256);
    ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });
    (void)model.update(0.0);
    const SceneId a = model.create_scene(named("INTRO"));
    const SceneId b = model.create_scene(named("VERSE"));
    const SceneId c = model.create_scene(named("CHORUS"));
    REQUIRE(c != pun::engine::no_scene);
    (void)model.update(20.0);
    REQUIRE(model.scenes().scenes.size() == 3);
    const auto setting = [&](SceneModSetting s) { return engine.modulation().modulator(0).values[at(s)]; };

    // Not a SCENE: nothing takes.
    CHECK_FALSE(set_mod_scene(model, 0, a, 0.5f));
    CHECK_FALSE(mod_scene_value(model, 0, a));
    // The SCENE square: its defaults (DEFAULT 0, SMOOTH 0), every scene unset.
    REQUIRE(set_mod_type(model, 0, ModType::scene));
    const auto& s = model.modulators().settings[0];
    CHECK(s.type == ModType::scene);
    CHECK(modulator_summary(s) == "DEFAULT 0% \xc2\xb7 0 MS");
    CHECK(mod_scene_default(model, 0) == 0.0f);
    CHECK_FALSE(mod_scene_value(model, 0, a));

    // Default and Smooth as knobs.
    CHECK(set_mod_ctl(model, 0, ModCtl::scene_default, 40.0f));
    CHECK(setting(SceneModSetting::default_value) == Approx(0.4f));
    CHECK(mod_ctl_text(ModCtl::scene_default, s, 40.0f) == "40%");
    CHECK(set_mod_ctl(model, 0, ModCtl::scene_smooth, 1.0f));
    CHECK(setting(SceneModSetting::smooth_ms) == Approx(5000.0f));
    CHECK(mod_ctl_text(ModCtl::scene_smooth, s, 1.0f) == "5.0 S");
    CHECK(mod_ctl_spec(ModCtl::scene_smooth, s).max == 1.0f);
    CHECK(perform_mod_value(model, {ModAction::Kind::ctl, 0, ModCtl::scene_smooth}, 0.0f));
    CHECK(setting(SceneModSetting::smooth_ms) == 0.0f);
    CHECK(modulator_summary(s) == "DEFAULT 40% \xc2\xb7 0 MS");

    // A scene's value: set (the same again writes nothing), read, unset.
    CHECK(set_mod_scene(model, 0, a, 0.6f));
    CHECK(engine.modulator_scene_value(0, a) == 0.6f);
    CHECK(mod_scene_value(model, 0, a) == 0.6f); // shows at once
    CHECK(set_mod_scene(model, 0, a, 0.6f));
    CHECK(set_mod_scene(model, 0, b, 7.0f)); // clamped
    CHECK(engine.modulator_scene_value(0, b) == 1.0f);
    CHECK(unset_mod_scene(model, 0, b));
    CHECK_FALSE(engine.modulator_scene_value(0, b));
    CHECK_FALSE(unset_mod_scene(model, 0, b)); // it was unset
    CHECK_FALSE(set_mod_scene(model, 0, 999, 0.5f)); // no such scene
    CHECK(scene_at(model, 2) == c);
    CHECK_FALSE(scene_at(model, 3));
    CHECK(scene_bar_name(model, 1) == "02 VERSE");

    // The painter: a press on DEFAULT's bar at the top; a drag to the third
    // bar at the bottom (the scenes on the line); a double-click unsets.
    const Rect area{0, 0, 388, 160};
    const auto g = layout_scene_grid(area, 3);
    ScenePainter painter;
    CHECK_FALSE(painter.press(model, 1, g, 0, g.bar[0].x + 5, g.bars.y)); // an empty slot
    CHECK_FALSE(painter.press(model, 0, g, 0, g.bar[3].right() + 20, g.bars.y)); // past the bars
    CHECK(painter.press(model, 0, g, 0, g.bar[0].x + 5, g.bars.y));
    CHECK(setting(SceneModSetting::default_value) == 1.0f);
    CHECK(painter.touched() == 0);
    CHECK_FALSE(painter.touched_position());
    CHECK(painter.drag(model, 0, g, 0, g.bar[2].x + 5, g.bars.bottom() - 1));
    CHECK(engine.modulator_scene_value(0, a).value_or(-1.0f) == Approx(0.5f)); // on the line
    CHECK(engine.modulator_scene_value(0, b) == 0.0f);
    CHECK(painter.touched() == 2);
    CHECK(painter.touched_position() == 1u);
    // Past the right end: the last bar.
    CHECK(painter.drag(model, 0, g, 0, area.right() + 50, g.bars.y));
    CHECK(engine.modulator_scene_value(0, c) == 1.0f);
    painter.release();
    CHECK_FALSE(painter.drag(model, 0, g, 0, g.bar[1].x, g.bars.y)); // not pressed
    CHECK(ScenePainter::unset(model, 0, g, 0, g.bar[3].x + 3));
    CHECK_FALSE(engine.modulator_scene_value(0, c));
    CHECK_FALSE(ScenePainter::unset(model, 0, g, 0, g.bar[0].x + 3)); // DEFAULT has no unset
    CHECK_FALSE(ScenePainter::unset(model, 0, g, 0, g.bar[3].x + 3)); // unset already
    // On a later page (first 1): bar 1 is the second scene.
    CHECK(painter.press(model, 0, layout_scene_grid(area, 2), 1, g.bar[1].x + 2, g.bars.y));
    CHECK(engine.modulator_scene_value(0, b) == 1.0f);
    CHECK(painter.touched_position() == 1u);
    CHECK_FALSE(painter.drag(model, 0, g, 0, g.bar[2].x, g.bars.y)); // the page turned under it
    painter.reset();

    // Learn names: the bars by position, Default and Smooth, PAGE ◂ ▸.
    const ModAction bar3{ModAction::Kind::scene, 12, ModCtl::count, 2};
    CHECK(mod_action_name(bar3) == "mod_m13_scene_v03");
    CHECK(parse_mod_action("mod_m13_scene_v03") == bar3);
    CHECK(parse_mod_action("mod_m13_scene_v100")->step == 99);
    CHECK(mod_action_name(*parse_mod_action("mod_m13_scene_v100")) == "mod_m13_scene_v100");
    CHECK_FALSE(parse_mod_action("mod_m13_scene_v00"));
    CHECK_FALSE(parse_mod_action("mod_m13_scene_v1"));
    CHECK_FALSE(parse_mod_action("mod_m13_scene_vx1"));
    CHECK_FALSE(parse_mod_action("mod_m13_scene_v1234"));
    CHECK(parse_mod_action("mod_m13_scene_default") == ModAction{ModAction::Kind::ctl, 12, ModCtl::scene_default});
    CHECK(parse_mod_action("mod_m13_scene_smooth") == ModAction{ModAction::Kind::ctl, 12, ModCtl::scene_smooth});
    const ModAction prev{ModAction::Kind::scene_page, 0, ModCtl::count, 0};
    const ModAction next{ModAction::Kind::scene_page, 0, ModCtl::count, 1};
    CHECK(mod_action_name(prev) == "mod_scene_prev");
    CHECK(mod_action_name(next) == "mod_scene_next");
    CHECK(parse_mod_action("mod_scene_prev") == prev);
    CHECK(parse_mod_action("mod_scene_next") == next);
    CHECK(is_mod_value_action("mod_m13_scene_v03"));
    CHECK(is_mod_value_action("mod_m13_scene_default"));
    CHECK(is_mod_value_action("mod_m13_scene_smooth"));
    CHECK_FALSE(is_mod_value_action("mod_scene_next"));

    // A bar as a value action (a CC, the free knob); an unset one reads
    // DEFAULT's value (what it sends).
    const ModAction v2{ModAction::Kind::scene, 0, ModCtl::count, 1};
    const ModAction v3{ModAction::Kind::scene, 0, ModCtl::count, 2};
    CHECK(perform_mod_value(model, v2, 0.333f));
    CHECK(engine.modulator_scene_value(0, b).value_or(-1.0f) == Approx(0.33f));
    CHECK(mod_knob_normal(model, v2).value_or(-1.0f) == Approx(0.33f));
    CHECK(mod_knob_normal(model, v3).value_or(-1.0f) == Approx(1.0f)); // unset: DEFAULT (100% from the press above)
    CHECK_FALSE(mod_knob_normal(model, {ModAction::Kind::scene, 0, ModCtl::count, 3})); // no 4th scene
    CHECK_FALSE(perform_mod_value(model, {ModAction::Kind::scene, 0, ModCtl::count, 3}, 0.5f));
    CHECK(mod_knob_normal(model, {ModAction::Kind::ctl, 0, ModCtl::scene_default}).value_or(-1.0f) == Approx(1.0f));
    ModulatorsUi ui;
    ui.set_scene_per_page(2);
    CHECK_FALSE(perform_mod_action(model, ui, v2)); // not a press
    CHECK_FALSE(perform_mod_action(model, ui, next)); // the page turns (no engine change)
    CHECK(ui.scene_first() == 2);
    CHECK_FALSE(perform_mod_action(model, ui, prev));
    CHECK(ui.scene_first() == 0);
    // Default is a modulation target (a setting); the scenes' values aren't.
    CHECK(mod_target_of(model, "mod_m01_scene_default") ==
          pun::engine::modulator_setting_address(0, at(SceneModSetting::default_value)));
    CHECK(mod_target_of(model, "mod_m01_scene_smooth") ==
          pun::engine::modulator_setting_address(0, at(SceneModSetting::smooth_ms)));
    CHECK_FALSE(mod_target_of(model, "mod_m01_scene_v01"));

    // The panel knobs: the type, Default, Smooth, then the bars in view.
    {
        const auto p = mod_knob_panel(0, s, 1, 2);
        CHECK(p.controls == std::vector<std::string>{"mod_m01_type", "mod_m01_scene_default", "mod_m01_scene_smooth",
                                                      "mod_m01_scene_v02", "mod_m01_scene_v03"});
        CHECK(p.kind_of(0) == KnobControlKind::choice(7));
        for (std::size_t i = 1; i < p.controls.size(); ++i) {
            CHECK_FALSE(p.kind_of(i).stepped());
            CHECK(is_mod_value_action(p.controls[i]));
        }
        CHECK(mod_knob_panel(0, s).controls.size() == 3); // no scenes in view
    }

    // Another type drops the values (ADR 0303); SCENE again starts unset.
    CHECK_FALSE(model.modulators().scene_values[0].empty());
    REQUIRE(set_mod_type(model, 0, ModType::lfo));
    CHECK(model.modulators().scene_values[0].empty());
    CHECK_FALSE(mod_scene_value(model, 0, b));
    CHECK_FALSE(perform_mod_value(model, v2, 0.5f));
    CHECK_FALSE(mod_knob_normal(model, v2));
    REQUIRE(set_mod_type(model, 0, ModType::scene));
    CHECK_FALSE(mod_scene_value(model, 0, b));
    CHECK(set_mod_scene(model, 0, b, 0.7f));
    // CLEAR too.
    REQUIRE(model.clear_modulator(0));
    CHECK(model.modulators().scene_values[0].empty());
}

TEST_CASE("scene modulator editor: the current scene from a rendered launch, the tile's line; a deleted scene",
          "[ui][modulators][scene]")
{
    using namespace pun::ui;
    using namespace pun::engine;
    Engine engine;
    engine.prepare(48000.0, 256);
    ViewModel model(engine, [&](const Command& cmd) { return engine.push_command(cmd); });
    (void)model.update(0.0);
    ClipContents held;
    held.beats = 4;
    ClipNote n;
    n.pitch = 60;
    n.start = 0;
    n.length = 3840;
    n.velocity = 100;
    held.notes.push_back(n);
    const ClipId clip = engine.clip_store().create(held);
    std::vector<SceneId> ids;
    for (const char* name : {"INTRO", "VERSE", "CHORUS"}) {
        auto sc = named(name);
        sc.slots = {clip};
        sc.beats = 4;
        ids.push_back(model.create_scene(sc));
    }
    auto settings = mod_type_settings(ModType::scene, true);
    settings.values[at(SceneModSetting::default_value)] = 0.2f;
    REQUIRE(model.set_modulator(2, settings));
    REQUIRE(set_mod_scene(model, 2, ids[1], 0.6f));
    double now = 0.0;
    // Renders 256 frames at a time (with update()s between, as the frames
    // would) until `done` (at most ~4 s: a launch waits for the bar), then 8 blocks more.
    const auto render = [&](const std::function<bool()>& done) {
        std::vector<float> l(256), r(256);
        float* outputs[] = {l.data(), r.data()};
        int extra = 8;
        for (int k = 0; k < 800 && extra > 0; ++k) {
            engine.render(nullptr, 0, outputs, 2, 256);
            Event e{};
            while (engine.pop_event(e)) {
            }
            if (k % 4 == 0) {
                now += 20.0;
                (void)model.update(now);
            }
            if (done()) {
                --extra;
            }
        }
        now += 20.0;
        (void)model.update(now);
    };
    render([] { return true; });
    // No current scene: DEFAULT.
    CHECK(model.modulators().scene == no_scene);
    CHECK_FALSE(current_scene_position(model));
    CHECK(mod_tile_line(model, 2) == "NO SCENE \xc2\xb7 20%");
    // VERSE launched with PLAY: current, its value out.
    REQUIRE(model.launch_scene(ids[1]));
    REQUIRE(engine.push_command(Command::make_transport(TransportAction::start, 0, false)));
    render([&] { return engine.modulator_scene() == ids[1]; });
    CHECK(engine.modulator_scene() == ids[1]);
    CHECK(model.modulators().scene == ids[1]);
    CHECK(current_scene_position(model) == 1u);
    CHECK(model.modulators().output[2] == Approx(0.6f));
    CHECK(mod_tile_line(model, 2) == "02 VERSE \xc2\xb7 60%");
    // An unset scene: DEFAULT, the scene named.
    REQUIRE(model.launch_scene(ids[2]));
    render([&] { return engine.modulator_scene() == ids[2]; });
    CHECK(current_scene_position(model) == 2u);
    CHECK(mod_tile_line(model, 2) == "03 CHORUS \xc2\xb7 20%");
    // The other types' tile line is their summary.
    CHECK(mod_tile_line(model, 0) == modulator_summary(model.modulators().settings[0]));
    // The playing scene deleted: DEFAULT (ADR 0303); its value gone.
    REQUIRE(model.launch_scene(ids[1]));
    render([&] { return engine.modulator_scene() == ids[1]; });
    REQUIRE(model.modulators().scene == ids[1]);
    REQUIRE(model.delete_scene(ids[1]));
    render([&] { return engine.modulator_scene() != ids[1]; });
    CHECK(model.modulators().scene_values[2].empty());
    CHECK(model.modulators().output[2] == Approx(0.2f));
    CHECK(mod_tile_line(model, 2).ends_with("20%"));
}

TEST_CASE("scene modulator editor: the demo states", "[ui][modulators][scene]")
{
    using namespace pun::ui;
    for (const auto& [name, now] : std::vector<std::pair<std::string, std::optional<std::size_t>>>{
             {"scene", 2}, {"scene-page2", 8}, {"scene-none", std::nullopt}}) {
        INFO(name);
        const auto d = parse_modulators_demo(name);
        REQUIRE(d);
        CHECK(d->selected == 12);
        CHECK(d->page == 1);
        CHECK(d->bank[12].type == ModType::scene);
        CHECK(d->scenes.size() == 10);
        CHECK(d->scene_now == now);
        pun::engine::Engine engine;
        engine.prepare(48000.0, 256);
        ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });
        demo_modulators_setup(model, *d);
        (void)model.update(0.0);
        REQUIRE(model.scenes().scenes.size() == 10);
        CHECK(model.modulators().scene_values[12].size() == 6);
        CHECK(mod_scene_value(model, 12, model.scenes().scenes[2].id).value_or(-1.0f) == Approx(0.9f));
        auto view = model.modulators();
        demo_scene_overlay(view, model.scenes(), *d);
        if (now) {
            CHECK(view.scene == model.scenes().scenes[*now].id);
            CHECK(view.output[12] == Approx(*now == 2 ? 0.9f : 0.6f));
        } else {
            CHECK(view.scene == pun::engine::no_scene);
            CHECK(view.output[12] == Approx(0.3f));
        }
    }
}
