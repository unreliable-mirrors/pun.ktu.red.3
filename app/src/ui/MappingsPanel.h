// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// MAPPINGS... (issue #181, ADR 0206): the set menu's panel listing every
// learned binding, stage-styled (0167: the frame's colours, big targets,
// never an OS dialog). It covers the frame under the top bar (opaque: the
// blocks under it don't paint), so the learn strip's WHAT'S MAPPED? line
// stays in view above it.
//
// - The learned rows, MIDI first, then keys: the control ("C2 CH1"), the
//   action in words ("TRACK FX SLOT 1 ON") and a FORGET.
// - DEFAULTS: the built-in bindings, greyed, without FORGET.
// - CLEAR LEARNED (keeps the defaults) and RESET ALL (the default mapping),
//   each two-step: the first tap arms it (red, TAP AGAIN), a second within
//   3 s does it. DONE and Esc close the panel.
// - The list scrolls: the wheel, a drag on the list, Up / Down, Page Up /
//   Page Down, Home / End.
// - A control moved while it is open (reveal()) lights its row and scrolls
//   to it.
// - Its controls are not learnable (they are no app actions). It takes the
//   keys while shown (nothing plays from the computer keys) and acts on the
//   press, as every control of the instrument.
//
// The list and the changes are pun/ui/mapping_list.hpp's; the frame applies
// a change (on_change) to the input manager and saves the mapping file.

#include <pun/engine/input_mapping.hpp>
#include <pun/ui/mapping_list.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace pun::app {

class MappingsPanel final : public juce::Component {
public:
    MappingsPanel();

    // A change to apply (FORGET, CLEAR LEARNED, RESET ALL) and the message
    // for it ("FORGOT C2 CH1 → TRACK FX SLOT 1 ON").
    std::function<void(engine::Mapping mapping, const juce::String& done)> on_change;
    // DONE or Esc: the panel is closed (the frame takes the keys back).
    std::function<void()> on_close;

    // Shows the panel at the top of the list; the mapping is the input
    // manager's (not owned; call set_mapping() again when it changes).
    void open(const engine::Mapping* mapping);
    void close();
    [[nodiscard]] bool is_open() const noexcept { return isVisible(); }
    void set_mapping(const engine::Mapping* mapping);
    // Once per frame: a two-step arm runs out after 3 s, a lit row after 2 s.
    void tick(double now_ms);
    // A control moved: its row lights and scrolls into view.
    void reveal(std::string_view control);

    enum class Button { clear, reset, done };
    static constexpr double arm_ms = 3000.0;
    static constexpr double reveal_ms = 2000.0;
    static constexpr int max_box_w = 1100;
    static constexpr int header_h = 76;
    static constexpr int footer_h = 112;
    static constexpr int row_h = 52;       // a learned row (a 44 px FORGET)
    static constexpr int default_row_h = 40;
    static constexpr int heading_h = 40;   // DEFAULTS
    static constexpr int forget_w = 132;
    static constexpr int button_w = 260;
    static constexpr int button_h = 88;

    // Geometry and state (tests).
    [[nodiscard]] const ui::MappingList& list() const noexcept { return list_; }
    [[nodiscard]] juce::Rectangle<int> box_bounds() const;
    [[nodiscard]] juce::Rectangle<int> list_bounds() const;
    [[nodiscard]] juce::Rectangle<int> button_bounds(Button b) const;
    // A learned row's FORGET, where it shows now (empty: scrolled out).
    [[nodiscard]] juce::Rectangle<int> forget_bounds(std::size_t learned_row) const;
    [[nodiscard]] bool armed(Button b) const noexcept { return armed_ && arm_ == b; }
    [[nodiscard]] int scroll() const noexcept { return scroll_; }
    [[nodiscard]] int max_scroll() const;
    void scroll_to(int y);
    [[nodiscard]] const std::string& revealed() const noexcept { return reveal_; }

    void paint(juce::Graphics& g) override;
    void resized() override;
    void mouseDown(const juce::MouseEvent& e) override;
    void mouseDrag(const juce::MouseEvent& e) override;
    void mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel) override;
    bool keyPressed(const juce::KeyPress& key) override;

private:
    struct Item {
        enum class Kind { learned, none, heading, builtin } kind;
        std::size_t row = 0; // into list_.learned / list_.defaults
        int y = 0;           // in the content, from the list's top
        int h = 0;
    };
    void rebuild();
    void press(Button b);
    void forget(std::size_t learned_row);
    [[nodiscard]] juce::Rectangle<int> item_bounds(const Item& item) const;

    const engine::Mapping* mapping_ = nullptr;
    ui::MappingList list_;
    std::vector<Item> items_;
    int content_h_ = 0;
    int scroll_ = 0;
    int drag_from_scroll_ = 0;
    bool dragging_list_ = false;
    bool armed_ = false;
    Button arm_ = Button::clear;
    double arm_until_ms_ = 0.0;
    double now_ms_ = 0.0;
    std::string reveal_;
    double reveal_until_ms_ = 0.0;
};

} // namespace pun::app
