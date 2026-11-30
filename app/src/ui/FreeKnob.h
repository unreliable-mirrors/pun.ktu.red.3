// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// A free knob turns the control touched last (issue #131, ADR 0151): the
// JUCE side of ui::FreeKnob (pun/ui/free_knob.hpp).
//
// - Touches: a mouse listener on the root sees every press under it. A press
//   on a tile or slider knob (ValueControl) with a learn action makes that
//   action the target; choices, switches and buttons don't. Blocks with
//   other continuous parts (SHAPE's handles) call touch() themselves.
// - Turns: turn() takes the mapper's free_knob app action and moves the
//   target relatively, through `perform` (the same path a learned value
//   action takes), reading its 0..1 through `read`.
// - tick() (once per frame): a target whose control went away (`read` gives
//   none) is cleared; the KNOB tag (a small lavender tag, top right) sits on
//   the target's knob while a free knob moved it in the last few seconds or
//   while it is dragged.
// - While `paused` (MIDI learn), touches and turns do nothing (a turn still
//   sets where its knob is).
// - Issue #236 (ADR 0275): a turn goes to `panel_turn` first; a focused
//   panel takes its knobs 1..N (PanelKnobController), the rest stay free.
//   The KNOB tag moves left of a K tag on the same knob (`tag_inset`).
//
// Message thread only.

#include "Controls.h"

#include <pun/engine/input_mapping.hpp>
#include <pun/ui/free_knob.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>
#include <optional>
#include <string>

namespace pun::app {

// The KNOB tag.
class FreeKnobTag final : public juce::Component {
public:
    FreeKnobTag();
    void paint(juce::Graphics& g) override;
    static constexpr int width = 40;
    static constexpr int height = 14;
};

class FreeKnobController final : private juce::MouseListener {
public:
    explicit FreeKnobController(juce::Component& root);
    ~FreeKnobController() override;
    FreeKnobController(const FreeKnobController&) = delete;
    FreeKnobController& operator=(const FreeKnobController&) = delete;

    // The target's 0..1 now; none: its control is gone.
    std::function<std::optional<float>(const std::string& action)> read;
    // Sets a value action (continuous, its 0..1 in `value`).
    std::function<void(const engine::AppAction& action)> perform;
    // True while touches and turns are ignored (MIDI learn).
    std::function<bool()> paused;
    // Where the tag goes for a target with no knob (a SHAPE handle), in the
    // root's coordinates; none: no tag.
    std::function<std::optional<juce::Rectangle<int>>(const std::string& action)> rect_of;
    // Issue #127: sees a turn (its move `delta` on the target) before it
    // moves the target; true: taken (assign mode's hold assigned it).
    std::function<bool(const engine::AppAction& knob, const std::string& target, float delta)> intercept;
    // Issue #236 (ADR 0275): sees a turn (its move `delta`) first; true: a
    // focused panel took it (the knob is one of the panel's 1..N).
    std::function<bool(const engine::AppAction& knob, float delta, double now_ms)> panel_turn;
    // Issue #236: how far left of the knob's right edge the KNOB tag goes (a
    // K tag sits in that corner).
    std::function<int(const std::string& action)> tag_inset;

    void touch(const std::string& action);
    // The mapper's free_knob action (engine::free_knob_action).
    void turn(const engine::AppAction& knob, double now_ms);
    // Issue #128: a knob's message that moved something else (a macro knob
    // on its MACRO): only where it is now, so a later free turn is relative
    // from here.
    void hear(const engine::AppAction& knob);
    void tick(double now_ms);

    [[nodiscard]] const ui::FreeKnob& model() const noexcept { return model_; }
    [[nodiscard]] const FreeKnobTag& tag() const noexcept { return tag_; }

private:
    void mouseDown(const juce::MouseEvent& e) override;
    [[nodiscard]] ValueControl* find(juce::Component& in) const;
    void place_tag(double now_ms);

    juce::Component& root_;
    ui::FreeKnob model_;
    FreeKnobTag tag_;
    juce::Component::SafePointer<ValueControl> control_; // the target's knob, when found
};

} // namespace pun::app
