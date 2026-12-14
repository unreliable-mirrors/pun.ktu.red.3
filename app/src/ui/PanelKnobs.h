// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// Panel knobs (issue #236, ADR 0275): the JUCE side of pun/ui/panel_knobs.hpp.
//
// - Sources: each block that has panels adds itself with a provider that
//   lists its panels now (ui::KnobPanel) in the block's own coordinates:
//   TRACK FX's slots, MIDI FX's slots (the row's tile and the detail, two
//   sources, one id), later SHAPE's groups, MASTER and the modulator editor
//   (#237, #238). A panel's areas and control rects count only while its
//   block is showing; a block that isn't still lists its panels (with no
//   areas), so the focus and the knobs stay.
// - Touches: a mouse listener on the root sees every press under it; a press
//   in a panel's area (on a control, a head or its empty space) of the block
//   it lands in focuses that panel and shows its K tags.
// - Turns: turn() takes a free knob message (the mapper's free_knob, or a
//   macro knob with no MACRO) and how far it moved (the free knob keeps the
//   knobs' positions). With a panel focused and the message's knob k <= N,
//   control k moves, relatively, through `read` and `perform` (a choice or a
//   switch steps, issue #239: `read_choice` and `set_choice`); it returns
//   true (taken). Else false: the free knob turns its target.
// - tick() (once per frame): the focus follows the panels (cleared when its
//   panel goes); the K tags (top right of each control on a knob; issue
//   #243: left of a value drawn in the label row, never on it) placed:
//   the only sign of the focus (ADR 0279: no frame). They are small opaque
//   children of the root, stacked just above the block they belong to (so a
//   panel or strip over that block covers them), and take no clicks.
// - While `paused` (MIDI learn): no focus changes, no turns, no tags.
//
// Message thread only.

#include <pun/engine/input_mapping.hpp>
#include <pun/ui/panel_knobs.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace pun::app {

// A K tag ("K3"): lavender, dark text.
class KnobTag final : public juce::Component {
public:
    KnobTag();
    void set_text(const juce::String& text);
    [[nodiscard]] const juce::String& text() const noexcept { return text_; }
    void paint(juce::Graphics& g) override;

private:
    juce::String text_;
};

class PanelKnobController final : private juce::MouseListener {
public:
    // A block's panels now, in the block's coordinates.
    using Provider = std::function<std::vector<ui::KnobPanel>()>;

    explicit PanelKnobController(juce::Component& root);
    ~PanelKnobController() override;
    PanelKnobController(const PanelKnobController&) = delete;
    PanelKnobController& operator=(const PanelKnobController&) = delete;

    void add_source(juce::Component& block, Provider provider);

    // A control's 0..1 now; none: it is gone.
    std::function<std::optional<float>(const std::string& action)> read;
    // Sets a value action (continuous, its 0..1 in `value`).
    std::function<void(const engine::AppAction& action)> perform;
    // Issue #239 (ADR 0279): a choice's or a switch's option now (0-based; a
    // switch: 0 OFF, 1 ON); none: it is gone.
    std::function<std::optional<int>(const std::string& action)> read_choice;
    // Sets a choice or a switch to option `option`.
    std::function<void(const std::string& action, int option)> set_choice;
    // True while taps and turns are ignored and nothing shows (MIDI learn).
    std::function<bool()> paused;
    // A free knob message's knob number (ADR 0275); none: not a knob.
    std::function<std::optional<int>(const engine::AppAction& knob)> knob_number;
    // How many knobs the controller has (the last one used): the K tags go
    // on that many controls; 0 (none known yet): on all of them.
    std::function<int()> knob_count;
    // Sees a panel turn before it moves the control; true: taken (assign
    // mode's held ASN, issue #127).
    std::function<bool(const engine::AppAction& knob, const std::string& target, float delta)> intercept;
    // The time now, in the same milliseconds as tick() and turn() (a tap shows the tags).
    std::function<double()> clock;
    static constexpr double step_rest_ms = 500.0;

    // A tap on panel `id` (tests, the demo).
    void focus(const std::string& id, double now_ms);
    // A free knob message that moved `delta` (the free knob's turn()); true:
    // a panel control took it.
    bool turn(const engine::AppAction& knob, float delta, double now_ms);
    void tick(double now_ms);
    // Debug (--demo-panel-knobs): the tags stay.
    void hold_tags(bool hold) noexcept { hold_tags_ = hold; }

    // Every block's panels now, merged by id, in the root's coordinates.
    [[nodiscard]] std::vector<ui::KnobPanel> panels() const;
    [[nodiscard]] const ui::PanelFocus& focus_model() const noexcept { return focus_; }
    // The K tag `action` wears now (0: none), and how far the free knob's
    // KNOB tag moves left of the control's right edge for it.
    [[nodiscard]] int tag_of(const std::string& action) const;
    [[nodiscard]] int tag_inset(const std::string& action) const;
    // For tests: the tags shown, and the union of the focused panel's areas
    // now (where a tap focuses it; empty: no focus, or not showing).
    [[nodiscard]] std::vector<const KnobTag*> shown_tags() const;
    [[nodiscard]] juce::Rectangle<int> focus_area() const;

private:
    struct Source {
        juce::Component* block = nullptr;
        Provider provider;
    };

    void mouseDown(const juce::MouseEvent& e) override;
    [[nodiscard]] bool is_paused() const { return paused && paused(); }
    [[nodiscard]] std::vector<ui::KnobPanel> panels_of(const Source& s) const;
    [[nodiscard]] juce::Component* top_of(juce::Component* c) const;
    // Issue #243: the values `block`'s controls draw in their label rows, by
    // action, in the root's coordinates (asked only while tags show).
    [[nodiscard]] std::vector<std::pair<std::string, ui::Rect>> label_row_values(const juce::Component& block) const;
    void place(double now_ms);
    void restack(juce::Component& c, juce::Component* top);

    juce::Component& root_;
    std::vector<Source> sources_;
    ui::PanelFocus focus_;
    // Issue #358 (ADR 0378): the choice a panel knob stepped last. When that
    // step put another control under the same knob (SHAPE's envelope switch
    // into PITCH, where K1 is Pitch), the rest of the same turn isn't the new
    // control's: the knob does nothing until it rested for step_rest_ms.
    struct Stepped {
        std::string panel;
        std::size_t control = 0;
        std::string action;
        double last_ms = 0.0;
    };
    std::optional<Stepped> stepped_;
    bool hold_tags_ = false;
    std::vector<std::unique_ptr<KnobTag>> tags_;
    struct Tagged {
        std::string action;
        int knob = 0;
        int inset = 0; // the tag's left edge, in from the control's right edge
    };
    std::vector<Tagged> tagged_;
    std::vector<std::pair<juce::Rectangle<int>, int>> placed_; // the tags placed (their knob)
};

} // namespace pun::app
