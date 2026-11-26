// The SONG CHAIN strip (issue #146) through a real window's peer: ▶ CHAIN
// plays the chain, the playing tile's bar cells move with only that tile
// repainted, a tap on a tile jumps to it on the next bar line (shown cued
// first), LOOP, a hand scene launch HOLDs it (RESUME shows, a tap rejoins),
// the wheel and a drag scroll the strip and hold the following until the
// next step, the map at 64 jumps too, ■ stops; nothing takes the keyboard
// focus. The window is 220 px tall (0118).

#include "Chain.h"

#include "support/pump_messages.hpp"

#include <pun/engine/engine.hpp>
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
        s.bars = bars;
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
    window.setBounds(area.getX(), area.getY(), 960, 220);
    chain.setBounds(0, 0, 960, 220);
    window.addAndMakeVisible(chain);
    window.addToDesktop(0);
    window.setVisible(true);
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
        peer->handleMouseEvent(juce::MouseInputSource::InputSourceType::mouse, at.toFloat(), mods,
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
