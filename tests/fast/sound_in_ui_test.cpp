// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// SOUND IN and RECENT SOUNDS as JUCE components (issue #81): no part takes
// keyboard focus; REC sends the engine's take command for the selected
// track, a KEEP tile STOP with its length (issue #98); the source cycles and MST turns monitoring off; LOAD asks for RECENT SOUNDS; a
// tap on a row loads it at once, OPEN FILE... opens the chooser; the arrows
// scroll; MIDI learn picks a part; once the track has a sound the block
// shows SHAPE. Driven through a window's peer, like the row's test: a headless
// one (issue #173), so the focus is JUCE's and the OS can't withhold it.

#include "SoundIn.h"

#include "support/headless_window.hpp"

#include <pun/engine/engine.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_test_macros.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <chrono>
#include <vector>

using pun::app::RecentSoundsComponent;
using pun::app::SoundInComponent;
using pun::engine::Command;
using pun::engine::CommandType;
using pun::engine::TrackSource;

namespace {

struct Host final : juce::Component {
    explicit Host(pun::ui::ViewModel& model) : block(model)
    {
        setWantsKeyboardFocus(true);
        addAndMakeVisible(block);
        addAndMakeVisible(recent);
        setSize(960, 372 + 220);
    }
    void resized() override
    {
        auto r = getLocalBounds();
        block.setBounds(r.removeFromTop(372));
        recent.setBounds(r);
    }
    SoundInComponent block;
    RecentSoundsComponent recent;
};

} // namespace

TEST_CASE("sound in: REC, KEEP, source, monitor, LOAD, RECENT SOUNDS taps and learn; no focus",
          "[ui][sound-in][focus]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    std::vector<Command> sent;
    pun::ui::ViewModel model(engine, [&](const Command& c) {
        sent.push_back(c);
        return engine.push_command(c);
    });
    REQUIRE(model.set_track_source(0, TrackSource::stereo(0)));

    pun::test::HeadlessWindow window;
    Host host(model);
    window.setSize(host.getWidth(), host.getHeight());
    window.addAndMakeVisible(host);
    window.show();
    auto* peer = window.getPeer();
    REQUIRE(peer != nullptr);
    auto& block = host.block;
    auto& recent = host.recent;
    pun::ui::LearnSession learn;
    block.set_learn(&learn);
    recent.set_learn(&learn);

    double now = 0.0;
    const auto frame = [&] {
        now += 20.0;
        (void)model.update(now);
        block.tick(0, now);
        recent.tick(now, 1'800'000'000'000);
    };
    frame();
    REQUIRE(block.showing_sound_in());

    // The host holds the focus, as the frame does (the headless peer is the
    // focused window: no OS focus to wait for, issue #173).
    host.grabKeyboardFocus();
    REQUIRE(host.hasKeyboardFocus(false));
    juce::Component* const before = juce::Component::getCurrentlyFocusedComponent();
    const auto focus_kept = [&] { return juce::Component::getCurrentlyFocusedComponent() == before; };

    juce::int64 time = juce::Time::currentTimeMillis();
    const auto press_at = [&](juce::Component& c, juce::Point<int> local) {
        REQUIRE(c.isShowing());
        const auto at = window.getLocalPoint(&c, local).toFloat();
        time += 1000;
        peer->handleMouseEvent(juce::MouseInputSource::InputSourceType::mouse, at,
                               juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier),
                               juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation,
                               time);
        peer->handleMouseEvent(juce::MouseInputSource::InputSourceType::mouse, at, juce::ModifierKeys(),
                               juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation,
                               time + 30);
        frame();
    };
    const auto click = [&](juce::Component& c) { press_at(c, c.getLocalBounds().getCentre()); };
    using P = SoundInComponent::Part;

    // No part wants the keys.
    for (auto* c : {&block.part(P::source), &block.part(P::monitor), &block.part(P::load), &block.part(P::rec),
                    &block.part(P::keep, 0), &block.part(P::keep, 2), &recent.part(RecentSoundsComponent::rows),
                    &recent.part(RecentSoundsComponent::up), &recent.part(RecentSoundsComponent::down)}) {
        CHECK_FALSE(c->getWantsKeyboardFocus());
    }
    // Issue #98: REC and KEEP 1 / 2 / 4 BARS share the big row, as tall; no take length.
    CHECK(block.part(P::rec).getHeight() == block.part(P::keep, 0).getHeight());
    CHECK(block.part(P::rec).getRight() < block.part(P::keep, 0).getX());
    CHECK(block.part(P::rec).getWidth() > block.part(P::keep, 0).getWidth());

    // REC: the engine's take command, a start; the press acts.
    sent.clear();
    click(block.part(P::rec));
    REQUIRE(sent.size() == 1);
    CHECK(sent.back().type == CommandType::stop_take);
    CHECK(sent.back().payload.stop_take.rec);
    CHECK(sent.back().payload.stop_take.track == 0);
    CHECK(focus_kept());

    // KEEP 2 BARS: STOP with its length; the track's take length is not touched.
    click(block.part(P::keep, 1));
    REQUIRE(sent.size() == 2);
    CHECK_FALSE(sent.back().payload.stop_take.rec);
    CHECK(sent.back().payload.stop_take.bars == 2);
    CHECK(engine.take_length(0) == 4);

    // Monitor, then the source cycles (IN 1-2 -> MST: monitoring off).
    click(block.part(P::monitor));
    CHECK(engine.track_status(0).monitor);
    click(block.part(P::source));
    CHECK(engine.track_status(0).source == TrackSource::master());
    CHECK_FALSE(engine.track_status(0).monitor);
    click(block.part(P::monitor)); // MST: unavailable
    CHECK_FALSE(engine.track_status(0).monitor);

    // LOAD asks for RECENT SOUNDS.
    int loads = 0;
    block.on_load = [&] { ++loads; };
    click(block.part(P::load));
    CHECK(loads == 1);

    // RECENT SOUNDS: a tap on a row loads it at once; OPEN FILE...; arrows.
    std::vector<std::size_t> picked;
    int opened = 0;
    recent.on_pick = [&](std::size_t row) { picked.push_back(row); };
    recent.on_open_file = [&] { ++opened; };
    recent.set_rows(pun::ui::demo_recent_rows(1'800'000'000'000));
    frame();
    auto& rows = recent.part(RecentSoundsComponent::rows);
    press_at(rows, {100, pun::ui::recent::row_h + 10}); // the second row
    REQUIRE(picked.size() == 1);
    CHECK(picked[0] == 1);
    click(recent.part(RecentSoundsComponent::down)); // a page: rows 3-5 and OPEN FILE...
    CHECK(recent.list().offset() == 3);
    press_at(rows, {100, 3 * pun::ui::recent::row_h + 10});
    CHECK(opened == 1);
    click(recent.part(RecentSoundsComponent::up));
    CHECK(recent.list().offset() == 0);
    // MIDI: next, next, load.
    recent.perform({pun::ui::SoundActionKind::recent_next}, true);
    recent.perform({pun::ui::SoundActionKind::recent_next}, true);
    recent.perform({pun::ui::SoundActionKind::recent_load}, true);
    REQUIRE(picked.size() == 2);
    CHECK(picked[1] == 1);
    CHECK(focus_kept());

    // MIDI learn: a tap picks the part instead of acting.
    learn.start();
    frame();
    sent.clear();
    click(block.part(P::rec));
    CHECK(learn.target() == "sound_rec");
    CHECK(sent.empty());
    click(block.part(P::keep, 2));
    CHECK(learn.target() == "sound_keep_4");
    press_at(rows, {100, 10});
    CHECK(learn.target() == "recent_load");
    click(recent.part(RecentSoundsComponent::down));
    CHECK(learn.target() == "recent_next");
    CHECK(picked.size() == 2);
    learn.stop();

    // With a sound, the block shows SHAPE: the SOUND IN parts go.
    auto snapshot = std::make_unique<pun::engine::ProjectSnapshot>();
    snapshot->zone.sample = pun::engine::Sample::make_mono(48000.0, std::vector<float>(4800, 0.25f));
    REQUIRE(model.publish_sound(0, std::move(snapshot)));
    frame();
    CHECK_FALSE(block.showing_sound_in());
    CHECK_FALSE(block.part(P::rec).isVisible());

    // A file over the block: DROP TO LOAD.
    block.set_drop(true);
    CHECK(block.drop());
    block.set_drop(false);
}
