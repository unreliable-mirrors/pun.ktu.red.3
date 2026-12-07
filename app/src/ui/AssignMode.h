// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// Assign mode's overlay (issue #125; ADR 0064, 0162), one component over the
// whole frame, on top while assign mode is on:
//
// - the lavender banner in the top bar's place ("ASSIGN M03 LFO · TAP A
//   CONTROL · DRAG FOR RANGE" and DONE; PANIC stays reachable), a 4 px
//   lavender frame round the screen;
// - every modulatable control on screen (a ModulatedControl whose value action
//   maps to a target, ui::assign_target, and STEP's steps) with a dashed
//   lavender outline and a "+" chip, or a solid one and its range ("+25%",
//   "-25..+25%"; ADR 0188) when the modulator already reaches it;
//   everything else under a veil that leaves it at 30%; the assigning
//   tile's ASN lit;
// - the pointer: a tap on a control assigns the type's default range, a
//   vertical drag scales it live, 0 removes (ui::AssignMode). Controls
//   underneath never see the press, so they don't change their own value.
//   The tiles, PAGE,
//   HEIGHT, the F1-F4 switcher and PANIC take their taps as usual
//   (pass-through: hitTest is false there).
// - Issue #127: a long press on ASN latches it one-shot; a held learned ASN
//   pad shows it while held, and a turned knob assigns (ui::AssignMode).
//
// It finds the controls by walking the root's children each frame (the same
// way the free knob finds its target, 0156), and repaints only what changed:
// the whole overlay when the set of outlines moves, else each outline whose
// chip changed. Drawing follows 0117: dashed frames filled as rectangles,
// texts through the text cache, outlines outside the clip skipped.

#include <pun/engine/input_mapping.hpp>
#include <pun/ui/assign_mode.hpp>
#include <pun/ui/view_model.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace pun::app {

class AssignOverlay final : public juce::Component {
public:
    // A target on screen (root coordinates).
    struct Item {
        std::string action;
        engine::ModAddress address{};
        juce::Rectangle<int> rect;
        std::optional<engine::ModRange> range; // assigned: its range (ADR 0188)
        bool pressed = false;
        friend bool operator==(const Item&, const Item&) = default;
    };

    AssignOverlay(ui::ViewModel& model, juce::Component& root);
    ~AssignOverlay() override;

    // Root coordinates, asked each frame while active.
    std::function<std::optional<juce::Rectangle<int>>()> banner_area;      // none: no banner
    std::function<std::vector<juce::Rectangle<int>>()> pass_through;      // taps go to what is under
    std::function<std::optional<juce::Rectangle<int>>(std::size_t)> asn_area; // the assigning tile's ASN
    std::function<std::vector<std::pair<std::string, juce::Rectangle<int>>>()> extra_targets;
    std::function<void(const juce::String& text, bool failure)> post_message;
    std::function<void(bool active)> on_active; // started or ended

    // ASN of `modulator` (latch, end or switch); DONE / Esc.
    void latch(std::size_t modulator);
    void end();
    // Issue #127: a long press on ASN, one-shot (the first target gesture
    // ends it).
    void latch_one_shot(std::size_t modulator);
    // Issue #127: a learned ASN pad's press and release (now_ms: the pad's
    // hold time). While it is held, a turned knob assigns:
    // - learned_turn: every learned value action's move, held or not (each
    //   action's last value is kept, so a turn is relative); true when it
    //   assigned (the caller doesn't perform it then).
    // - free_turn: a free knob moved by `delta` on its target (the action
    //   touched last); true when it assigned.
    // A knob whose control has no target (or is the modulator's own) moves
    // its control as usual.
    void pad(std::size_t modulator, bool pressed, double now_ms);
    bool learned_turn(const engine::AppAction& action);
    // Issue #128: as above for a knob (`action`, keyed by its name) whose
    // control is `target` (a macro knob: its MACRO's Value).
    bool learned_turn(const engine::AppAction& action, const std::string& target);
    bool free_turn(const engine::AppAction& knob, const std::string& target, float delta);
    // The control the held pad's knob assigns now ("": none).
    [[nodiscard]] const std::string& hold_action() const noexcept { return hold_action_; }
    [[nodiscard]] bool active() const noexcept { return mode_.active(); }
    [[nodiscard]] const ui::AssignMode& mode() const noexcept { return mode_; }

    // Every frame after the view model's update.
    void tick();

    [[nodiscard]] const std::vector<Item>& items() const noexcept { return items_; }
    [[nodiscard]] const Item* item_at(juce::Point<int> p) const;
    [[nodiscard]] juce::Rectangle<int> done_rect() const noexcept { return done_; }
    [[nodiscard]] const juce::String& banner_text() const noexcept { return banner_; }

    // The pointer in root coordinates (the mouse handlers; tests drive them
    // directly without a window).
    void press_at(juce::Point<int> p);
    void drag_to(juce::Point<int> p);
    void release_at(juce::Point<int> p);

    bool hitTest(int x, int y) override;
    void paint(juce::Graphics& g) override;
    void mouseDown(const juce::MouseEvent& e) override;
    void mouseDrag(const juce::MouseEvent& e) override;
    void mouseUp(const juce::MouseEvent& e) override;

    static constexpr int frame_px = 4;

private:
    void collect(juce::Component& in, std::vector<Item>& out) const;
    void report(ui::AssignResult r);
    void paint_item(juce::Graphics& g, const Item& item) const;
    [[nodiscard]] static juce::Rectangle<int> chip_rect(const Item& item);
    [[nodiscard]] static juce::String chip_text(const Item& item);

    ui::ViewModel& model_;
    juce::Component& root_;
    ui::AssignMode mode_;
    std::vector<Item> items_;
    std::vector<juce::Rectangle<int>> pass_;
    std::optional<juce::Rectangle<int>> banner_area_;
    std::optional<juce::Rectangle<int>> asn_;
    juce::Rectangle<int> done_;
    juce::String banner_;
    // The press: on an item (its action), on DONE, or nothing.
    std::optional<std::string> down_action_;
    // Issue #127: the hold's knob on this control; the learned knobs' last values.
    std::string hold_action_;
    std::map<std::string, float, std::less<>> learned_;
    bool hold_turn(std::string_view knob, const std::string& action, float delta);
    void announce(bool was, std::size_t before); // on_active after a change
    bool down_done_ = false;
    juce::Point<int> down_at_;
};

} // namespace pun::app
