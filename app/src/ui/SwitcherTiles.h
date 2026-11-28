// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The F1-F4 switcher's tiles (ADR 0048): the shown tab filled, a peek dashed.
//
// Issue #154: a click on a tile is a press, the mouse-up its release, so a
// tap latches the tab and a hold peeks, as the F keys do (the frame drives
// ui::Switcher through on_press / on_release). Hit-tested against the Look's
// tiles, at every bottom height. In MIDI learn a press picks the tab's learn
// action (ui::tab_action_name) instead, and each tile shows its tag. The
// tiles never take the keyboard focus, and repaint only on a change.

#include <pun/engine/input_mapping.hpp>
#include <pun/ui/switcher.hpp>
#include <pun/ui/top_bar.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <array>
#include <functional>
#include <optional>

namespace pun::app {

class SwitcherTiles final : public juce::Component {
public:
    struct Look {
        std::array<juce::String, ui::tab_count> names;
        ui::Tab shown = ui::Tab::context;
        ui::Tab latched = ui::Tab::context;
        bool peeking = false;
        bool folded = false;
        std::array<juce::Rectangle<int>, ui::tab_count> tiles; // in this component's coordinates
        // MIDI learn (filled by set() from the session and the mapping).
        bool learn = false;
        int learn_target = -1; // the tab waiting for a MIDI control
        std::array<juce::String, ui::tab_count> tags;
        bool operator==(const Look&) const = default;
    };

    SwitcherTiles();

    void set(const Look& look); // repaints only on a change
    void set_learn(ui::LearnSession* learn) noexcept { learn_ = learn; }
    void set_mapping(const engine::Mapping* mapping) noexcept { mapping_ = mapping; }

    // A click on a tile (outside MIDI learn): the press, and its release on
    // the mouse-up.
    std::function<void(ui::Tab)> on_press;
    std::function<void(ui::Tab)> on_release;

    [[nodiscard]] const Look& look() const noexcept { return look_; }
    [[nodiscard]] std::optional<ui::Tab> tab_at(juce::Point<int> p) const noexcept;

    void paint(juce::Graphics& g) override;
    void mouseDown(const juce::MouseEvent& e) override;
    void mouseUp(const juce::MouseEvent& e) override;

private:
    Look look_;
    ui::LearnSession* learn_ = nullptr;
    const engine::Mapping* mapping_ = nullptr;
    std::optional<ui::Tab> pressed_; // the tab this click pressed
};

} // namespace pun::app
