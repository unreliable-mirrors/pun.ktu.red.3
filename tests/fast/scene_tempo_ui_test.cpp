// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// A tempo per scene in the app (issue #340; ADR 0370, 0394): the texts and
// edits, the launch column's and the chain's marks, the top bar's tempo tile
// in each state (its own, on the next beat, a ramp, a scene's) against a
// rendering engine, the demo states, and the scene strip's TEMPO and RAMP
// with their undo, typing and MIDI learn through a headless window.

#include "Chain.h"
#include "Scenes.h"
#include "TopBar.h"

#include "support/headless_window.hpp"

#include <pun/engine/engine.hpp>
#include <pun/ui/mapping_list.hpp>
#include <pun/ui/scenes_view.hpp>
#include <pun/ui/shortcut.hpp>
#include <pun/ui/song_chain.hpp>
#include <pun/ui/top_bar.hpp>
#include <pun/ui/tracks_row.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

using pun::app::ScenesComponent;
using pun::app::TopBarComponent;
using pun::engine::Command;
using pun::engine::SceneContents;
using pun::ui::BarPart;
using pun::ui::SceneActionKind;
using pun::ui::TempoTile;
using pun::ui::ViewModel;

namespace {

SceneContents scene(const char* name, double tempo = 0.0, std::uint32_t ramp = 0, std::uint32_t beats = 16)
{
    SceneContents c;
    c.name = name;
    c.beats = beats;
    c.tempo_bpm = tempo;
    c.ramp_bars = ramp;
    return c;
}

struct Rig {
    pun::engine::Engine engine;
    ViewModel model{engine, [this](const Command& c) { return engine.push_command(c); }};
    std::vector<float> buffer = std::vector<float>(256);
    double now = 0.0;

    Rig()
    {
        engine.prepare(48000.0, 256);
        (void)model.update(now);
    }
    void block()
    {
        float* out = buffer.data();
        engine.render(&out, 1, 256);
        now += 256 / 48.0;
        (void)model.update(now);
    }
    [[nodiscard]] pun::ui::TempoLook look() const { return pun::ui::tempo_look(model.state().transport, true); }
};

} // namespace

TEST_CASE("scene tempo: the texts and the strip's edits", "[ui][scenes][tempo]")
{
    using namespace pun::ui;
    CHECK(tempo_text(140.0) == "140");
    CHECK(tempo_text(128.5) == "128.5");
    CHECK(tempo_text(99.95) == "99.95");
    CHECK(tempo_text(100.0) == "100");

    auto c = scene("DROP");
    CHECK(scene_tempo_mark(c).empty());
    CHECK(scene_tempo_look(c).tempo == "TEMPO OFF");
    CHECK(scene_tempo_look(c).ramp == "RAMP OFF");
    CHECK_FALSE(scene_tempo_look(c).on);
    // A step with no TEMPO starts from the tempo playing.
    CHECK(with_tempo_step(c, 120.0, 1, false).tempo_bpm == 121.0);
    CHECK(with_tempo_step(c, 120.0, -1, true).tempo_bpm == 119.9);
    c = with_tempo(c, 139.996);
    CHECK(c.tempo_bpm == 140.0);
    CHECK(scene_tempo_mark(c) == "140 BPM");
    CHECK(with_tempo_step(c, 90.0, 1, false).tempo_bpm == 141.0); // from its own
    CHECK(with_tempo(c, 999.0).tempo_bpm == 300.0);
    CHECK(with_tempo_step(with_tempo(c, 20.0), 90.0, -1, false).tempo_bpm == 20.0);

    // RAMP: 0-16 by a bar; the value's tap goes OFF, 1, 2, 4, 8, 16, OFF.
    CHECK(with_ramp_step(c, -1).ramp_bars == 0);
    CHECK(with_ramp_step(c, 1).ramp_bars == 1);
    std::vector<std::uint32_t> taps;
    for (int k = 0; k < 6; ++k) {
        c = with_next_ramp(c);
        taps.push_back(c.ramp_bars);
    }
    CHECK(taps == std::vector<std::uint32_t>{1, 2, 4, 8, 16, 0});
    c.ramp_bars = 3;
    CHECK(with_next_ramp(c).ramp_bars == 4);
    c.ramp_bars = 16;
    CHECK(with_ramp_step(c, 1).ramp_bars == 16);
    CHECK(scene_tempo_look(c).ramp_max);
    c.ramp_bars = 1;
    CHECK(scene_tempo_look(c).ramp == "RAMP 1 BAR");
    CHECK(scene_tempo_mark(c) == "TO 140 BPM");
    const auto off = without_tempo(c);
    CHECK_FALSE(off.has_tempo());
    CHECK(off.ramp_bars == 1); // kept
    CHECK(scene_tempo_mark(off).empty());

    CHECK(scene_tempo_change(c, off) == "TEMPO OFF");
    CHECK(scene_tempo_change(off, c) == "TEMPO 140");
    CHECK(scene_tempo_change(c, with_ramp_step(c, 3)) == "RAMP 4 BARS");
    CHECK(scene_tempo_change(scene("A"), c) == "TEMPO 140 \xc2\xb7 RAMP 1 BAR");
    CHECK(scene_tempo_change(c, c).empty());

    for (const auto kind : {SceneActionKind::tempo_down, SceneActionKind::tempo_up, SceneActionKind::tempo_now,
                            SceneActionKind::tempo_off, SceneActionKind::ramp_down, SceneActionKind::ramp_up}) {
        const auto name = scene_action_name({kind});
        INFO(name);
        REQUIRE(parse_scene_action(name));
        CHECK(parse_scene_action(name)->kind == kind);
        CHECK(app_action_words(name).known);
    }
    CHECK(app_action_words("scene_tempo_now").text == "SCENE TEMPO NOW");
}

TEST_CASE("scene tempo: the launch column and the chain show it, filled when a launch changes the tempo",
          "[ui][scenes][chain][tempo]")
{
    using namespace pun::ui;
    Rig rig;
    const auto verse = rig.model.create_scene(scene("VERSE"));
    const auto drop = rig.model.create_scene(scene("DROP", 140.0));
    const auto outro = rig.model.create_scene(scene("OUTRO", 120.0, 4));
    REQUIRE(rig.model.append_chain_step(verse));
    REQUIRE(rig.model.append_chain_step(drop));
    REQUIRE(rig.model.append_chain_step(outro));
    (void)rig.model.update(rig.now);
    const auto& v = rig.model.scenes();
    auto state = rig.model.state();
    CHECK(scene_row_look(v, 0, state, true).tempo.empty());
    CHECK(scene_row_look(v, 1, state, true).tempo == "140 BPM");
    CHECK(scene_row_look(v, 1, state, true).tempo_moves);
    CHECK(scene_row_look(v, 2, state, true).tempo == "TO 120 BPM");
    CHECK_FALSE(scene_row_look(v, 2, state, true).tempo_moves); // 120 plays
    state.transport.song_tempo_bpm = 140.0;
    CHECK_FALSE(scene_row_look(v, 1, state, true).tempo_moves);
    CHECK(scene_row_look(v, 2, state, true).tempo_moves);

    const auto& chain = rig.model.chain();
    pun::engine::ChainPositionEvent stopped{};
    CHECK(chain_tile_look(chain, v, stopped, 0).tempo.empty());
    CHECK(chain_tile_look(chain, v, stopped, 1).tempo == "140 BPM");
    CHECK(chain_tile_look(chain, v, stopped, 1).tempo_short == "140");
    CHECK(chain_tile_look(chain, v, stopped, 2).tempo == "TO 120 BPM");
    // NEXT names the jump coming, at every height of the strip.
    auto p = stopped;
    p.step_id = chain.steps[0].step.id;
    p.step = 0;
    p.next = 1;
    p.flags = static_cast<std::uint8_t>(pun::engine::ChainPositionEvent::playing |
                                        (static_cast<unsigned>(pun::engine::ChainPositionEvent::Next::step)
                                         << pun::engine::ChainPositionEvent::next_shift));
    CHECK(chain_now_next(chain, v, p).next == "NEXT \xc2\xb7 02 DROP \xc2\xb7 140 BPM");
}

TEST_CASE("top bar: the tempo tile in each state, against the engine", "[ui][topbar][tempo]")
{
    Rig rig;
    const auto verse = rig.model.create_scene(scene("VERSE", 0.0, 0, 4));
    const auto jump = rig.model.create_scene(scene("DROP", 140.0, 0, 4));
    const auto ramp = rig.model.create_scene(scene("BREAK", 100.0, 1, 4));
    CHECK(rig.look() == pun::ui::TempoLook{TempoTile::own, "BPM  INT", "120.00", false});
    CHECK(pun::ui::tempo_look(rig.model.state().transport, false).label == "BPM");
    REQUIRE(rig.model.play());
    REQUIRE(rig.model.launch_scene(verse));
    for (int k = 0; k < 400; ++k) {
        rig.block();
        REQUIRE(rig.look().kind == TempoTile::own); // no TEMPO: nothing moves
    }

    // A jump: the scene's, with the set's own beside it; never "ON NEXT BEAT".
    REQUIRE(rig.model.launch_scene(jump));
    for (int k = 0; k < 500; ++k) {
        rig.block();
        const auto l = rig.look();
        REQUIRE((l.kind == TempoTile::own || l.kind == TempoTile::scene));
    }
    CHECK(rig.look() == pun::ui::TempoLook{TempoTile::scene, "SET'S 120", "140.00", false});

    // A ramp down to 100 over a bar: the value moves, the label says where to.
    REQUIRE(rig.model.launch_scene(ramp));
    std::vector<std::string> values;
    for (int k = 0; k < 900; ++k) {
        rig.block();
        const auto l = rig.look();
        REQUIRE((l.kind == TempoTile::ramp || l.kind == TempoTile::scene));
        if (l.kind == TempoTile::ramp) {
            CHECK(l.label == "TO 100");
            CHECK_FALSE(l.rising);
            if (values.empty() || values.back() != l.value) {
                values.push_back(l.value);
            }
        }
    }
    // One value a beat (the beat's own tempo), each lower than the last.
    CHECK(values.size() == 4);
    CHECK(std::is_sorted(values.rbegin(), values.rend()));
    CHECK(rig.look() == pun::ui::TempoLook{TempoTile::scene, "SET'S 120", "100.00", false});
    CHECK(rig.model.set_tempo_bpm() == 120.0);

    // By hand: on the next beat, then the set's own.
    REQUIRE(rig.model.set_tempo(101.0));
    CHECK(rig.look() == pun::ui::TempoLook{TempoTile::pending, "ON NEXT BEAT", "101.00", false});
    for (int k = 0; k < 200; ++k) {
        rig.block();
    }
    CHECK(rig.look() == pun::ui::TempoLook{TempoTile::own, "BPM  INT", "101.00", false});
    CHECK(rig.model.set_tempo_bpm() == 101.0);

    // Up, and STOP in the middle: held there, no longer moving.
    REQUIRE(rig.model.edit_scene(ramp, scene("BREAK", 141.0, 4, 4)));
    REQUIRE(rig.model.launch_scene(ramp));
    for (int k = 0; k < 2000 && rig.model.state().transport.tempo_bpm < 110.0; ++k) {
        rig.block();
    }
    CHECK(rig.look().kind == TempoTile::ramp);
    CHECK(rig.look().rising);
    REQUIRE(rig.model.stop());
    for (int k = 0; k < 200; ++k) {
        rig.block();
    }
    CHECK(rig.look().kind == TempoTile::scene);
    CHECK(rig.look().label == "SET'S 101");
}

TEST_CASE("top bar: a set opened shows its tempo at once, not as a ramp", "[ui][topbar][tempo]")
{
    Rig rig;
    auto set = rig.engine.capture_set();
    set.transport.tempo_bpm = 111.0;
    REQUIRE(rig.engine.restore_set(set));
    (void)rig.model.update(rig.now); // no block rendered: no device
    CHECK(rig.look() == pun::ui::TempoLook{TempoTile::pending, "ON NEXT BEAT", "111.00", false});
    CHECK_FALSE(rig.model.state().transport.tempo_from_scene());
    for (int k = 0; k < 200; ++k) {
        rig.block();
        REQUIRE_FALSE(rig.model.state().transport.tempo_from_scene());
    }
    CHECK(rig.look() == pun::ui::TempoLook{TempoTile::own, "BPM  INT", "111.00", false});
}

TEST_CASE("scene tempo: the demo states", "[ui][scenes][tempo]")
{
    for (const char* name : {"tempo", "tempodown", "temposcene", "tempostrip", "tempostripoff"}) {
        INFO(name);
        Rig rig;
        const auto demo = pun::ui::parse_scenes_demo(name);
        REQUIRE(demo);
        const auto setup = pun::ui::demo_scenes_setup(rig.model, *demo);
        rig.model.set_scenes_overlay([&](ViewModel::ScenesView& v) { pun::ui::demo_scenes_view(v, *demo, setup); });
        rig.model.set_state_overlay([&](pun::ui::ViewState& s, double now) {
            pun::ui::demo_scenes_state(s, rig.model.scenes(), *demo, now);
        });
        (void)rig.model.update(1000.0); // beat 2
        const auto l = pun::ui::tempo_look(rig.model.state().transport, true);
        const std::string n = name;
        if (n == "tempo") {
            CHECK(l == pun::ui::TempoLook{TempoTile::ramp, "TO 140", "122.50", true});
        } else if (n == "tempodown") {
            CHECK(l == pun::ui::TempoLook{TempoTile::ramp, "TO 96", "134.50", false});
        } else {
            CHECK(l == pun::ui::TempoLook{TempoTile::scene, "SET'S 120", "140.00", false});
        }
        CHECK(rig.model.scenes().find(setup.scenes[4])->contents.tempo_bpm == 96.0);
        rig.model.set_scenes_overlay(nullptr);
        rig.model.set_state_overlay(nullptr);
    }
}

TEST_CASE("scene tempo: the strip's TEMPO and RAMP, undo, typing and learn at 1280 and 1920; no focus",
          "[ui][scenes][tempo][focus]")
{
    const pun::ui::ScopedKeyPlatform keys(pun::ui::KeyPlatform::other);
    juce::ScopedJuceInitialiser_GUI juce_init;
    for (const int window_w : {1280, 1920}) {
        INFO("window " << window_w);
        pun::ui::FrameOptions o;
        o.width = window_w;
        o.height = window_w == 1280 ? 800 : 1080;
        o.view = pun::ui::View::scenes;
        const auto frame = pun::ui::layout_frame(o);

        Rig rig;
        auto& model = rig.model;
        model.history().set_clock([] { return 0.0; }); // runs fold however long the test takes (issue #460)
        const auto verse = model.create_scene(scene("VERSE"));
        const auto drop = model.create_scene(scene("DROP"));
        (void)model.update(rig.now);
        pun::ui::TrackList list(16, 3);
        pun::ui::RowScroll row_scroll;

        pun::test::HeadlessWindow window;
        window.setWantsKeyboardFocus(true);
        ScenesComponent grid(model);
        grid.set_row(&list, &row_scroll);
        std::vector<juce::String> messages;
        grid.post_message = [&](const juce::String& t, pun::ui::MessageKind) { messages.push_back(t); };
        grid.return_focus = [&] { window.grabKeyboardFocus(); };
        window.setSize(frame.stop_row.w, frame.scene_grid.bottom() - frame.stop_row.y);
        grid.setBounds(window.getLocalBounds());
        window.addAndMakeVisible(grid);
        window.show();
        window.grabKeyboardFocus();
        auto* peer = window.getPeer();
        REQUIRE(peer != nullptr);
        const auto tick = [&] {
            rig.now += 16.0;
            const auto dirty = model.update(rig.now);
            grid.tick(dirty, rig.now);
        };
        juce::int64 time = juce::Time::currentTimeMillis();
        const auto click_at = [&](juce::Component& c, juce::Point<int> at, juce::ModifierKeys button) {
            REQUIRE(c.isShowing());
            const auto p = window.getLocalPoint(&c, at).toFloat();
            time += 1000;
            for (const auto mods : {button, juce::ModifierKeys()}) {
                peer->handleMouseEvent(juce::MouseInputSource::InputSourceType::mouse, p, mods,
                                       juce::MouseInputSource::defaultPressure,
                                       juce::MouseInputSource::defaultOrientation, time);
                time += 30;
            }
            tick();
        };
        const juce::ModifierKeys left(juce::ModifierKeys::leftButtonModifier);
        const auto tap = [&](const char* name) {
            INFO(name);
            auto* b = grid.strip_button(name);
            REQUIRE(b != nullptr);
            CHECK_FALSE(b->getWantsKeyboardFocus());
            CHECK(b->getWidth() >= 44);
            CHECK(b->getHeight() >= 42);
            CHECK(grid.getLocalBounds().contains(b->getBounds()));
            click_at(*b, b->getLocalBounds().getCentre(), left);
        };
        const auto contents = [&](pun::engine::SceneId id) { return model.scenes().find(id)->contents; };
        const auto steps0 = model.history().size(); // the set's UNDO (issue #460)
        const auto text = [&](const char* name) { return grid.strip_button(name)->text(); };
        tick();

        // The strip on DROP: TEMPO OFF, RAMP dimmed and without effect.
        click_at(grid.play(1), {20, 20}, juce::ModifierKeys(juce::ModifierKeys::rightButtonModifier));
        REQUIRE(grid.strip_scene() == drop);
        CHECK(text("tempo") == "TEMPO OFF");
        CHECK(text("ramp") == "RAMP OFF");
        CHECK(grid.strip_button("off")->selected());
        for (const char* n : {"ramp-", "ramp", "ramp+"}) {
            CHECK(grid.strip_button(n)->unavailable());
        }
        tap("ramp+");
        CHECK(contents(drop).ramp_bars == 0);
        tap("off"); // already: no step
        CHECK(model.history().size() == steps0);

        // USE NOW takes the tempo playing; + a BPM; RAMP then works.
        REQUIRE(model.set_tempo(133.25));
        tap("now");
        CHECK(contents(drop).tempo_bpm == 133.25);
        CHECK(text("tempo") == "TEMPO 133.25");
        CHECK_FALSE(grid.strip_button("off")->selected());
        CHECK_FALSE(grid.strip_button("ramp+")->unavailable());
        CHECK(grid.strip_button("ramp-")->unavailable()); // at OFF
        tap("tempo+");
        CHECK(contents(drop).tempo_bpm == 134.25);
        tap("tempo-");
        tap("tempo-");
        CHECK(contents(drop).tempo_bpm == 132.25);
        tap("ramp+");
        tap("ramp"); // the next of 1, 2, 4, 8, 16
        CHECK(contents(drop).ramp_bars == 2);
        CHECK(text("ramp") == "RAMP 2 BARS");
        // Steps of the set's UNDO (issue #460): the set's tempo typed, USE NOW,
        // the TEMPO - / + run, the RAMP run (its clock stands still: runs fold).
        auto& history = model.history();
        CHECK(history.size() == steps0 + 4);
        CHECK(history.undo_label() == "RAMP DROP");
        REQUIRE(history.undo() == pun::ui::SetHistory::Outcome::done);
        CHECK(contents(drop).ramp_bars == 0);
        CHECK(contents(drop).tempo_bpm == 132.25);
        REQUIRE(history.redo() == pun::ui::SetHistory::Outcome::done);
        CHECK(contents(drop).ramp_bars == 2);
        // OFF: RAMP kept, dimmed; undo brings the tempo back.
        tap("off");
        CHECK_FALSE(contents(drop).has_tempo());
        CHECK(contents(drop).ramp_bars == 2);
        CHECK(grid.strip_button("ramp")->unavailable());
        REQUIRE(history.undo() == pun::ui::SetHistory::Outcome::done);
        tick();
        CHECK(contents(drop).tempo_bpm == 132.25);

        // Typed, as the top bar's: Enter sets, Esc keeps; the keys go back.
        const auto type = [&](const char* digits) {
            for (const char* d = digits; *d != '\0'; ++d) {
                CHECK(peer->handleKeyPress(juce::KeyPress(*d, {}, static_cast<juce::juce_wchar>(*d))));
            }
        };
        tap("tempo");
        CHECK(grid.typing());
        CHECK(text("tempo") == "132.25_");
        type("97.5");
        CHECK(text("tempo") == "97.5_");
        CHECK(peer->handleKeyPress(juce::KeyPress(juce::KeyPress::returnKey)));
        CHECK_FALSE(grid.typing());
        CHECK(contents(drop).tempo_bpm == 97.5);
        CHECK(juce::Component::getCurrentlyFocusedComponent() == &window);
        tap("tempo");
        type("60");
        CHECK(peer->handleKeyPress(juce::KeyPress(juce::KeyPress::escapeKey)));
        CHECK(contents(drop).tempo_bpm == 97.5);
        // Emptied: refused, kept.
        tap("tempo");
        CHECK(peer->handleKeyPress(juce::KeyPress(juce::KeyPress::backspaceKey)));
        CHECK(peer->handleKeyPress(juce::KeyPress(juce::KeyPress::returnKey)));
        CHECK(messages.back() == "TEMPO 20 - 300");
        CHECK(contents(drop).tempo_bpm == 97.5);
        // Enter on the tempo shown gives a scene without one that tempo.
        tap("off");
        tap("tempo");
        CHECK(text("tempo") == "133.25_");
        CHECK(peer->handleKeyPress(juce::KeyPress(juce::KeyPress::returnKey)));
        CHECK(contents(drop).tempo_bpm == 133.25);
        CHECK(contents(verse).tempo_bpm == 0.0);

        // DUP carries both.
        tap("dup");
        const auto copy = grid.strip_scene();
        REQUIRE(copy != drop);
        CHECK(contents(copy).tempo_bpm == 133.25);
        CHECK(contents(copy).ramp_bars == 2);

        // MIDI learn: the strip's parts pick their actions.
        pun::ui::LearnSession learn;
        grid.set_learn(&learn);
        learn.start();
        tick();
        const std::pair<const char*, const char*> parts[] = {{"tempo-", "scene_tempo_down"}, {"tempo+", "scene_tempo_up"},
                                                             {"now", "scene_tempo_now"},     {"off", "scene_tempo_off"},
                                                             {"ramp-", "scene_ramp_down"},   {"ramp+", "scene_ramp_up"}};
        for (const auto& [button, action] : parts) {
            INFO(button);
            click_at(grid, grid.strip_button(button)->getBounds().getCentre(), left);
            CHECK(learn.target() == action);
        }
        CHECK(contents(copy).tempo_bpm == 133.25);
        learn.stop();
        tick();
        // Learned: the strip's scene while it is open; else the one playing.
        grid.perform({SceneActionKind::tempo_up}, true);
        CHECK(contents(copy).tempo_bpm == 134.25);
        tap("done");
        messages.clear();
        grid.perform({SceneActionKind::tempo_now}, true);
        REQUIRE(messages.size() == 1);
        CHECK(messages.back() == "NO SCENE PLAYING");
        model.set_scenes_overlay([verse](ViewModel::ScenesView& v) { v.launch.playing = verse; });
        tick();
        grid.perform({SceneActionKind::ramp_up}, true);
        CHECK(messages.back() == juce::String::fromUTF8("01 VERSE \xc2\xb7 RAMP NEEDS A TEMPO"));
        grid.perform({SceneActionKind::tempo_now}, true);
        CHECK(contents(verse).tempo_bpm == 133.25);
        CHECK(messages.back() == juce::String::fromUTF8("01 VERSE \xc2\xb7 TEMPO 133.25"));
        grid.perform({SceneActionKind::ramp_up}, true);
        CHECK(contents(verse).ramp_bars == 1);
        grid.perform({SceneActionKind::ramp_up}, false); // a release does nothing
        CHECK(contents(verse).ramp_bars == 1);
        tick();
        CHECK(grid.info(0).look().contains("TO 133.25 BPM"));

        CHECK_FALSE(grid.hasKeyboardFocus(true));
        model.set_scenes_overlay(nullptr);
        window.removeFromDesktop();
    }
}

TEST_CASE("top bar: the tempo tile repaints when a ramp starts and ends", "[ui][topbar][tempo]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    Rig rig;
    for (const int width : {1280, 1920}) {
        TopBarComponent bar(rig.model);
        bar.setBounds(0, 0, width, 48);
        double tempo = 120.0;
        double to = 120.0;
        rig.model.set_state_overlay([&](pun::ui::ViewState& s, double) {
            s.transport.tempo_bpm = tempo;
            s.transport.grid_tempo_bpm = static_cast<float>(tempo);
            s.transport.song_tempo_bpm = to;
            s.transport.own_tempo_bpm = 120.0;
        });
        const auto look = [&] {
            rig.now += 16.0;
            bar.tick(rig.model.update(rig.now), rig.now);
            // It draws (the slope, the labels) without a window.
            juce::Image image(juce::Image::ARGB, width, 48, true);
            juce::Graphics g(image);
            bar.tile(BarPart::tempo).paint(g);
            return bar.tile(BarPart::tempo).look();
        };
        const auto own = look();
        to = 140.0;
        const auto ramp = look();
        CHECK(ramp != own);
        CHECK(ramp.contains("TO 140"));
        tempo = 130.0;
        CHECK(look() != ramp);
        tempo = 140.0;
        CHECK(look().contains("SET'S 120"));
        rig.model.set_state_overlay(nullptr);
    }
}
