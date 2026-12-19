// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The SONG CHAIN strip (issue #146) through a real window's peer: ▶ CHAIN
// plays the chain, the playing tile's bar cells move with only that tile
// repainted, a tap on a tile jumps to it on the next bar line (shown cued
// first), LOOP, a hand scene launch HOLDs it (RESUME shows, a tap rejoins),
// the wheel and a drag scroll the strip and hold the following until the
// next step, the map at 64 jumps too, ■ stops; nothing takes the keyboard
// focus. The window is 220 px tall (0118). Issue #147: editing at 400 (the
// second case). Issue #149: MIDI learn on the line (the third case).

#include "Chain.h"

#include "support/desktop_window.hpp"
#include "support/pump_messages.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/input_mapping.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_test_macros.hpp>

using pun::app::ChainComponent;
using pun::app::ChainPart;
using pun::engine::Command;
using pun::engine::SceneContents;

TEST_CASE("song chain ui: play, the bar cells, jumps, LOOP, HELD / RESUME, scrolling and the map; no focus",
          "[ui][chain][desktop]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const Command& c) { return engine.push_command(c); });
    std::vector<float> buffer(512);
    double now = 0.0;

    // Three scenes, a chain of 30 steps (2, 4 and 1 x 2 bars): 2036 px of tiles.
    std::vector<pun::engine::SceneId> scenes;
    for (const auto& [name, bars] : std::vector<std::pair<std::string, std::uint32_t>>{{"INTRO", 2}, {"VERSE", 4}, {"FILL", 1}}) {
        SceneContents s;
        s.name = name;
        s.beats = bars * 4;
        scenes.push_back(model.create_scene(s));
    }
    for (int i = 0; i < 30; ++i) {
        const auto k = static_cast<std::size_t>(i % 3);
        REQUIRE(model.append_chain_step(scenes[k], pun::engine::ChainStep::default_length, k == 2 ? 2 : 1));
    }

    juce::Component window;
    ChainComponent chain(model);
    chain.set_height(pun::ui::BottomHeight::normal);
    const auto area = juce::Desktop::getInstance().getDisplays().getPrimaryDisplay()->userBounds.toNearestInt();
    window.setBounds(area.getX(), area.getY(), 1096, 220);
    chain.setBounds(0, 0, 1096, 220);
    window.addAndMakeVisible(chain);
    pun::test::show_on_desktop(window);
    auto* peer = window.getPeer();
    REQUIRE(peer != nullptr);

    const auto frame = [&] {
        float* out = buffer.data();
        engine.render(&out, 1, 512);
        now += 512 / 48.0;
        chain.tick(model.update(now), now);
    };
    const auto run = [&](int blocks) {
        for (int k = 0; k < blocks; ++k) {
            frame();
        }
    };
    const auto run_until = [&](auto&& done, int blocks) {
        for (int k = 0; k < blocks && !done(); ++k) {
            frame();
        }
        return done();
    };
    const auto playing = [&] { return pun::ui::chain_playing_index(model.chain(), model.state().chain); };
    frame();

    juce::int64 time = juce::Time::currentTimeMillis();
    const auto mouse = [&](juce::Point<int> at, juce::ModifierKeys mods) {
        time += 20;
        pun::test::send_mouse(*peer, juce::MouseInputSource::InputSourceType::mouse, at.toFloat(), mods,
                              juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation, time);
    };
    const auto left = juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier);
    const auto click_at = [&](juce::Component& c, juce::Point<int> at) {
        REQUIRE(c.isShowing());
        CHECK_FALSE(c.getWantsKeyboardFocus());
        const auto p = window.getLocalPoint(&c, at);
        time += 1000; // never a double-click
        mouse(p, left);
        mouse(p, juce::ModifierKeys());
        frame();
    };
    const auto tap = [&](juce::Component& c) { click_at(c, c.getLocalBounds().getCentre()); };
    auto& strip = chain.strip();

    // Stopped: the tiles, ▶ CHAIN, no RESUME.
    REQUIRE(strip.isShowing());
    REQUIRE(strip.tiles().size() == 30);
    CHECK(strip.tile_bounds(0).getWidth() == 48);  // 2 bars
    CHECK(strip.tile_bounds(1).getWidth() == 96);  // 4 bars
    CHECK(strip.tile_bounds(2).getWidth() == 48);  // 1 bar x 2
    CHECK(strip.looks()[2].diamond);
    CHECK_FALSE(chain.part(ChainPart::Kind::resume).isVisible());
    CHECK(chain.part(ChainPart::Kind::play).look() == "00");
    CHECK(chain.part(ChainPart::Kind::map).isShowing());

    // ▶ CHAIN: step 1 plays (the transport starts with it).
    tap(chain.part(ChainPart::Kind::play));
    REQUIRE(run_until([&] { return playing().has_value(); }, 400));
    CHECK(*playing() == 0u);
    CHECK(chain.part(ChainPart::Kind::play).look() == "10");
    CHECK(strip.looks()[0].state == pun::ui::ChainTileState::playing);
    CHECK(strip.looks()[1].state == pun::ui::ChainTileState::next);

    // A bar line inside the step: only the playing tile repaints.
    {
        const auto full = strip.full_repaints();
        const auto tiles = strip.tile_repaints();
        REQUIRE(run_until([&] { return model.state().chain.bar == 1; }, 400));
        CHECK(strip.looks()[0].bar == 1);
        CHECK(strip.full_repaints() == full);
        CHECK(strip.tile_repaints() == tiles + 1);
    }

    // A tap on tile 5 (VERSE): cued, then playing on the bar line.
    {
        const auto r = strip.tile_bounds(4);
        click_at(strip, r.getCentre());
        REQUIRE(run_until([&] { return pun::ui::chain_cued_index(model.chain(), model.state().chain).has_value(); }, 40));
        CHECK(strip.looks()[4].state == pun::ui::ChainTileState::cued);
        REQUIRE(run_until([&] { return playing() == std::optional<std::size_t>(4); }, 400));
        CHECK(strip.looks()[4].state == pun::ui::ChainTileState::playing);
    }

    // LOOP.
    tap(chain.part(ChainPart::Kind::loop));
    CHECK(model.chain().loop);
    CHECK(chain.part(ChainPart::Kind::loop).look() == "1");

    // A hand scene launch HOLDs the chain: RESUME shows; a tap rejoins.
    REQUIRE(model.launch_scene(scenes[2]));
    REQUIRE(run_until([&] { return model.state().chain.is_held(); }, 400));
    run(2);
    REQUIRE(chain.part(ChainPart::Kind::resume).isShowing());
    CHECK(strip.looks()[4].status == "HELD");
    tap(chain.part(ChainPart::Kind::resume));
    REQUIRE(run_until([&] { return !model.state().chain.is_held() && playing() == std::optional<std::size_t>(5); }, 400));
    run(2);
    CHECK_FALSE(chain.part(ChainPart::Kind::resume).isVisible());

    // The wheel and a drag scroll the strip and hold the following.
    CHECK(strip.offset() == 0);
    strip.mouseWheelMove(juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(), {}, {}, 0.0f, 0.0f, 0.0f,
                                          0.0f, 0.0f, &strip, &strip, juce::Time(), {}, juce::Time(), 1, false),
                         juce::MouseWheelDetails{0.0f, -0.3f, false, false, false});
    frame();
    CHECK(strip.offset() == 96); // a notch: 4 bars
    CHECK(chain.follow_held());
    {
        const auto from = window.getLocalPoint(&strip, juce::Point<int>(600, 70));
        time += 1000;
        mouse(from, left);
        for (int k = 1; k <= 6; ++k) {
            mouse(from + juce::Point<int>(-60 * k / 6, 0), left);
        }
        mouse(from + juce::Point<int>(-60, 0), juce::ModifierKeys());
        frame();
    }
    CHECK(strip.offset() == 156);

    // At 64: the map; a tap on its last block jumps there.
    chain.set_height(pun::ui::BottomHeight::folded);
    frame();
    CHECK_FALSE(strip.isVisible());
    auto& map = chain.part(ChainPart::Kind::map);
    REQUIRE(map.isShowing());
    REQUIRE(chain.map_blocks().size() == 30);
    {
        const auto& b = chain.map_blocks().back();
        click_at(map, {4 + b.x + b.w / 2, map.getHeight() / 2});
    }
    REQUIRE(run_until([&] { return playing() == std::optional<std::size_t>(29); }, 600));

    // ■ stops the chain (the transport's STOP).
    tap(chain.part(ChainPart::Kind::play));
    REQUIRE(run_until([&] { return !model.state().chain.is_playing(); }, 40));
    CHECK(chain.part(ChainPart::Kind::play).look() == "00");

    for (auto* c : chain.getChildren()) {
        CHECK_FALSE(c->getWantsKeyboardFocus());
        CHECK_FALSE(c->hasKeyboardFocus(true));
    }
    window.removeFromDesktop();
}

// Issue #147: editing at 400 through the peer. The window is 220 px tall
// (0118: a covered point gets no mouse events), so the 400 px chain is
// moved up by 180 px to reach its edit strip and picker (the tiles' lower
// part stays in view), and back down for the line.
TEST_CASE("song chain ui at 400: select, the edit strip, the picker, FROM SEL, the heights and undo; no focus",
          "[ui][chain][desktop]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const Command& c) { return engine.push_command(c); });
    std::vector<float> buffer(512);
    double now = 0.0;

    std::vector<pun::engine::SceneId> scenes;
    for (const auto& [name, bars] : std::vector<std::pair<std::string, std::uint32_t>>{{"INTRO", 2}, {"VERSE", 4}, {"FILL", 1}}) {
        SceneContents s;
        s.name = name;
        s.beats = bars * 4;
        scenes.push_back(model.create_scene(s));
    }
    for (int i = 0; i < 6; ++i) {
        REQUIRE(model.append_chain_step(scenes[static_cast<std::size_t>(i % 3)]));
    }

    juce::Component window;
    ChainComponent chain(model);
    std::vector<pun::ui::BottomHeight> asked;
    chain.on_set_height = [&](pun::ui::BottomHeight h) {
        asked.push_back(h);
        chain.set_height(h);
    };
    std::vector<juce::String> messages;
    chain.post_message = [&](const juce::String& text, pun::ui::MessageKind) { messages.push_back(text); };
    double history_ms = 0.0; // the set's UNDO merges by its clock (issue #460)
    model.history().set_clock([&] { return history_ms; });
    chain.set_height(pun::ui::BottomHeight::normal);
    const auto area = juce::Desktop::getInstance().getDisplays().getPrimaryDisplay()->userBounds.toNearestInt();
    window.setBounds(area.getX(), area.getY(), 960, 220);
    chain.setBounds(0, 0, 960, 400);
    window.addAndMakeVisible(chain);
    pun::test::show_on_desktop(window);
    auto* peer = window.getPeer();
    REQUIRE(peer != nullptr);

    const auto frame = [&] {
        float* out = buffer.data();
        engine.render(&out, 1, 512);
        now += 512 / 48.0;
        chain.tick(model.update(now), now);
    };
    const auto run_until = [&](auto&& done, int blocks) {
        for (int k = 0; k < blocks && !done(); ++k) {
            frame();
        }
        return done();
    };
    const auto playing = [&] { return pun::ui::chain_playing_index(model.chain(), model.state().chain); };
    frame();

    juce::int64 time = juce::Time::currentTimeMillis();
    const auto mouse = [&](juce::Point<int> at, juce::ModifierKeys mods) {
        time += 20;
        pun::test::send_mouse(*peer, juce::MouseInputSource::InputSourceType::mouse, at.toFloat(), mods,
                              juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation, time);
    };
    const auto left = juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier);
    const auto click_at = [&](juce::Component& c, juce::Point<int> at, juce::ModifierKeys button) {
        INFO("a click on " << c.getBounds().toString());
        REQUIRE(c.isShowing());
        CHECK_FALSE(c.getWantsKeyboardFocus());
        const auto p = window.getLocalPoint(&c, at);
        REQUIRE(window.getLocalBounds().contains(p));
        time += 1000; // never a double-click
        mouse(p, juce::ModifierKeys());
        mouse(p, button);
        mouse(p, juce::ModifierKeys());
        frame();
    };
    const auto tap = [&](juce::Component& c) { click_at(c, c.getLocalBounds().getCentre(), left); };
    auto& strip = chain.strip();
    const auto tile_point = [&](std::size_t i) {
        // Low in the tile: in view when the chain is moved up.
        const auto r = strip.tile_bounds(i);
        return juce::Point<int>(r.getCentreX(), r.getBottom() - 6);
    };
    const auto up = [&] { chain.setTopLeftPosition(0, -180); };
    const auto down = [&] { chain.setTopLeftPosition(0, 0); };

    // 220: + STEP grows it to 400; nothing is selected yet, the hint shows.
    auto& step_part = chain.part(ChainPart::Kind::step);
    REQUIRE(step_part.isShowing());
    tap(step_part);
    REQUIRE(asked.size() == 1);
    CHECK(asked.back() == pun::ui::BottomHeight::grown);
    CHECK_FALSE(chain.selected());
    up();
    frame();
    REQUIRE(chain.part(ChainPart::Kind::hint).isShowing());
    CHECK_FALSE(chain.len_value().isVisible());
    CHECK(chain.part(ChainPart::Kind::pick_label).isShowing());
    REQUIRE(chain.picker_layout().tiles.size() == 3);

    // At 400 a tap selects (no jump), outlined; again deselects.
    click_at(strip, tile_point(1), left);
    CHECK(chain.selected() == 1u);
    CHECK(strip.looks()[1].selected);
    CHECK_FALSE(model.state().chain.is_playing());
    click_at(strip, tile_point(1), left);
    CHECK_FALSE(chain.selected());
    CHECK_FALSE(strip.looks()[1].selected);

    // Back to 220: a long press (here a right-click) selects and grows it.
    chain.set_height(pun::ui::BottomHeight::normal);
    down();
    frame();
    click_at(strip, strip.tile_bounds(2).getCentre(), juce::ModifierKeys(juce::ModifierKeys::rightButtonModifier));
    CHECK(asked.back() == pun::ui::BottomHeight::grown);
    CHECK(chain.selected() == 2u);
    up();
    frame();
    REQUIRE(chain.len_value().isShowing());
    CHECK_FALSE(chain.part(ChainPart::Kind::hint).isVisible());
    CHECK(chain.edit_button("scene")->text() == juce::String::fromUTF8("03 \xc2\xb7 FILL"));
    CHECK(chain.len_value().text() == "LEN 1");
    CHECK(chain.edit_button("default")->getBounds().getWidth() >= 44);

    // REPEAT +, LEN +, DEFAULT.
    tap(*chain.edit_button("rep+"));
    CHECK(model.chain().steps[2].step.repeat == 2);
    CHECK(chain.rep_value().text() == juce::String::fromUTF8("\xc3\x97" "2"));
    tap(*chain.edit_button("len+"));
    CHECK(model.chain().steps[2].step.length == 2);
    CHECK(chain.len_value().text() == "LEN 2");
    CHECK(strip.looks()[2].diamond);
    tap(*chain.edit_button("default"));
    CHECK(model.chain().steps[2].step.scene_length());
    CHECK(chain.edit_button("rep-")->isShowing());

    // A drag on LEN: three bars more, one step of the set's UNDO.
    {
        history_ms += 1000.0; // the taps before are a step of their own
        const auto before = model.history().size();
        auto& v = chain.len_value();
        const auto from = window.getLocalPoint(&v, v.getLocalBounds().getCentre());
        time += 1000;
        mouse(from, juce::ModifierKeys());
        mouse(from, left);
        for (int k = 1; k <= 8; ++k) {
            mouse(from + juce::Point<int>(80 * k / 8, 0), left);
        }
        mouse(from + juce::Point<int>(80, 0), juce::ModifierKeys());
        frame();
        CHECK(model.chain().steps[2].step.length == 4); // 1 + 80 / 24
        CHECK(model.history().size() == before + 1);
        // Ctrl+Z (the frame's key, here the call) undoes the whole drag.
        CHECK(model.history().undo() == pun::ui::SetHistory::Outcome::done);
        CHECK(model.chain().steps[2].step.scene_length());
        CHECK(model.history().redo() == pun::ui::SetHistory::Outcome::done);
        CHECK(model.chain().steps[2].step.length == 4);
    }

    // MOVE ▶: the selection goes with the step.
    const auto id = model.chain().steps[2].step.id;
    tap(*chain.edit_button("move>"));
    CHECK(model.chain().steps[3].step.id == id);
    CHECK(chain.selected() == 3u);
    // DUP: the copy is selected.
    tap(*chain.edit_button("dup"));
    REQUIRE(model.chain().steps.size() == 7);
    CHECK(chain.selected() == 4u);
    CHECK(model.chain().steps[4].step.id != id);

    // The scene: the picker turns to this step's scene; a tap sets it.
    tap(*chain.edit_button("scene"));
    CHECK(chain.picker_mode() == pun::ui::ChainPickerMode::scene);
    CHECK(chain.part(ChainPart::Kind::pick_label).look().startsWith("SCENE OF|STEP 05"));
    CHECK(chain.picker_tile(2)->text() == "03 FILL");
    tap(*chain.picker_tile(0));
    CHECK(model.chain().steps[4].step.scene == scenes[0]);
    CHECK(chain.picker_mode() == pun::ui::ChainPickerMode::add);

    // + SCENE with a selection: inserted after it, and selected.
    tap(*chain.picker_tile(1));
    REQUIRE(model.chain().steps.size() == 8);
    CHECK(model.chain().steps[5].step.scene == scenes[1]);
    CHECK(chain.selected() == 5u);

    // The two-step delete: the bin, then the check.
    click_at(chain.step_delete(), {22, 22}, left);
    CHECK(chain.step_delete().state() == pun::ui::TwoStepDelete::State::armed);
    click_at(chain.step_delete(), {66, 22}, left);
    REQUIRE(model.chain().steps.size() == 7);
    CHECK(chain.selected() == 5u); // the step now at its place
    CHECK(messages.back().startsWith("DELETED STEP 06"));

    // Without a selection, + SCENE appends.
    click_at(strip, tile_point(5), left); // deselects
    REQUIRE_FALSE(chain.selected());
    CHECK(chain.part(ChainPart::Kind::pick_label).look().startsWith("+ SCENE|AT END"));
    tap(*chain.picker_tile(2));
    REQUIRE(model.chain().steps.size() == 8);
    CHECK(model.chain().steps[7].step.scene == scenes[2]);
    CHECK(chain.selected() == 7u);

    // ▶ FROM SEL (the line, at 400) plays from the selected step; a tap on
    // a tile while it plays selects, it doesn't jump.
    down();
    frame();
    click_at(strip, strip.tile_bounds(1).getCentre(), left);
    REQUIRE(chain.selected() == 1u);
    tap(step_part);
    REQUIRE(run_until([&] { return playing().has_value(); }, 400));
    CHECK(*playing() == 1u);
    click_at(strip, strip.tile_bounds(3).getCentre(), left);
    CHECK(chain.selected() == 3u);
    frame();
    CHECK_FALSE(pun::ui::chain_cued_index(model.chain(), model.state().chain));

    // ■ stops; ▶ CHAIN plays from step 1 and folds the chain to 64.
    tap(chain.part(ChainPart::Kind::play));
    REQUIRE(run_until([&] { return !model.state().chain.is_playing(); }, 40));
    asked.clear();
    tap(chain.part(ChainPart::Kind::play));
    REQUIRE(asked.size() == 1);
    CHECK(asked.back() == pun::ui::BottomHeight::folded);
    CHECK_FALSE(strip.isVisible());
    CHECK_FALSE(chain.len_value().isVisible());
    CHECK_FALSE(chain.part(ChainPart::Kind::pick_label).isVisible());
    REQUIRE(run_until([&] { return playing() == std::optional<std::size_t>(0); }, 400));
    // At 64, + STEP grows it again; the selection is kept.
    REQUIRE(step_part.isShowing());
    tap(step_part);
    CHECK(asked.back() == pun::ui::BottomHeight::grown);
    CHECK(chain.selected() == 3u);

    for (auto* c : chain.getChildren()) {
        CHECK_FALSE(c->getWantsKeyboardFocus());
        CHECK_FALSE(c->hasKeyboardFocus(true));
    }
    window.removeFromDesktop();
}

TEST_CASE("song chain ui: MIDI learn picks a part, its tag shows, the learned control performs it (issue #149)",
          "[ui][chain][desktop]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const Command& c) { return engine.push_command(c); });
    std::vector<float> buffer(512);
    double now = 0.0;
    for (const auto* name : {"A", "B", "C"}) {
        SceneContents s;
        s.name = name;
        s.beats = 8;
        REQUIRE(model.append_chain_step(model.create_scene(s)));
    }

    juce::Component window;
    ChainComponent chain(model);
    pun::ui::LearnSession learn;
    chain.set_learn(&learn);
    chain.set_height(pun::ui::BottomHeight::normal);
    const auto area = juce::Desktop::getInstance().getDisplays().getPrimaryDisplay()->userBounds.toNearestInt();
    window.setBounds(area.getX(), area.getY(), 1280, 220);
    chain.setBounds(0, 0, 1280, 220);
    window.addAndMakeVisible(chain);
    pun::test::show_on_desktop(window);
    auto* peer = window.getPeer();
    REQUIRE(peer != nullptr);

    const auto frame = [&] {
        float* out = buffer.data();
        engine.render(&out, 1, 512);
        now += 512 / 48.0;
        chain.tick(model.update(now), now);
    };
    const auto run_until = [&](auto&& done, int blocks) {
        for (int k = 0; k < blocks && !done(); ++k) {
            frame();
        }
        return done();
    };
    const auto playing = [&] { return pun::ui::chain_playing_index(model.chain(), model.state().chain); };
    juce::int64 time = juce::Time::currentTimeMillis();
    const auto click = [&](juce::Point<int> at) {
        time += 1000;
        pun::test::send_mouse(*peer, juce::MouseInputSource::InputSourceType::mouse, at.toFloat(),
                              juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier),
                              juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation, time);
        time += 20;
        pun::test::send_mouse(*peer, juce::MouseInputSource::InputSourceType::mouse, at.toFloat(), juce::ModifierKeys(),
                              juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation, time);
        frame();
    };
    const auto hit = [&](pun::ui::ChainAction a) {
        for (const auto& h : chain.learn_hits()) {
            if (h.action == a) {
                return juce::Rectangle<int>(h.rect.x, h.rect.y, h.rect.w, h.rect.h).getCentre();
            }
        }
        return juce::Point<int>(-1, -1); // none: the pick fails below
    };
    frame();
    CHECK(chain.learn_hits().empty());
    CHECK_FALSE(chain.part(ChainPart::Kind::resume).isVisible());

    // Learn on: the targets show (RESUME too, not HELD), and a tap on ▶
    // picks it without playing.
    learn.start();
    frame();
    REQUIRE(chain.learn_hits().size() == 7); // with EXPORT (issue #160)
    CHECK(chain.part(ChainPart::Kind::resume).isVisible());
    click(hit(pun::ui::ChainAction::play));
    CHECK(learn.target() == "chain_play");
    for (int k = 0; k < 40; ++k) {
        frame();
    }
    CHECK_FALSE(model.state().chain.is_playing());
    CHECK_FALSE(model.state().transport.playing);

    // NEXT ▶ (over NOW · NEXT): picked, then a MIDI note is learned for it.
    click(hit(pun::ui::ChainAction::next));
    REQUIRE(learn.target() == "chain_next");
    const auto learned = learn.take(pun::engine::ControlEvent::press("midi:ch1:note:50", 1.0f));
    REQUIRE(learned);
    CHECK(learned->app == "chain_next");
    pun::engine::InputMapper mapper(pun::ui::learn_binding(pun::engine::default_mapping(), learned->control, learned->app));
    chain.set_mapping(&mapper.mapping());
    frame();
    CHECK(pun::ui::learned_tag(mapper.mapping(), "chain_next") == "N50");

    // Learn off: the line as before; ▶ CHAIN plays.
    learn.stop();
    frame();
    CHECK(chain.learn_hits().empty());
    CHECK_FALSE(chain.part(ChainPart::Kind::resume).isVisible());
    click(chain.part(ChainPart::Kind::play).getBounds().getCentre());
    REQUIRE(run_until([&] { return playing() == std::optional<std::size_t>(0); }, 400));

    // The learned note jumps to the next step, as a tap would.
    std::vector<Command> commands;
    std::vector<pun::engine::AppAction> actions;
    mapper.handle(pun::engine::ControlEvent::press("midi:ch1:note:50", 1.0f), commands, &actions);
    mapper.handle(pun::engine::ControlEvent::release("midi:ch1:note:50"), commands, &actions);
    REQUIRE(actions.size() == 2);
    for (const auto& a : actions) {
        const auto action = pun::ui::parse_chain_action(a.name);
        REQUIRE(action);
        chain.perform(*action, a.pressed);
    }
    REQUIRE(run_until([&] { return playing() == std::optional<std::size_t>(1); }, 400));

    for (auto* c : chain.getChildren()) {
        CHECK_FALSE(c->hasKeyboardFocus(true));
    }
    window.removeFromDesktop();
}
