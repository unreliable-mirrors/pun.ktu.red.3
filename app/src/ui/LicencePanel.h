// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// LICENCE (issue #210, ADR 0241): the set menu's panel with the AGPLv3's
// Appropriate Legal Notices, stage-styled like MAPPINGS... (0167: the
// frame's colours, OCR A, big targets, never an OS dialog). It covers the
// frame under the top bar (opaque: the blocks under it don't paint).
//
// - The header: pun.ktu.red/3 and the version, the copyright, free software
//   under the AGPLv3 with NO WARRANTY, the source link and the tag.
// - The tabs THIRD-PARTY NOTICES, CONTENT LICENCE and AGPLv3, each a text
//   compiled into the exe (works offline), and DONE. A tap acts on the press.
// - The text is wrapped to the width once (OCR A is monospaced) and only the
//   lines in view are drawn, each from the text image cache.
// - It scrolls: the wheel, a drag on the text, Up / Down, Page Up / Page
//   Down, Home / End; Left / Right (or Tab) change the tab; DONE, Esc and
//   Enter close it. It takes the keys while shown (nothing plays under it).
// - Opened from the set menu's LICENCE... or by the app action "licence"
//   (learnable by that name in the mapping, ui::licence_action).
//
// The header, tabs and wrapping are pun/ui/licence_view.hpp's.

#include <pun/ui/licence_view.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>
#include <string_view>
#include <vector>

namespace pun::app {

// The texts compiled into the exe (BinaryData): THIRD-PARTY-NOTICES,
// CONTENT-LICENSE and LICENSE (the AGPLv3), UTF-8.
[[nodiscard]] std::string_view licence_text(ui::LicenceTab tab);

class LicencePanel final : public juce::Component {
public:
    LicencePanel();

    // DONE, Esc or Enter: the panel is closed (the frame takes the keys back).
    std::function<void()> on_close;

    // The app's version, for the header ("3.0.1").
    void set_version(const juce::String& version);
    // Shows the panel on `tab` at the top of its text.
    void open(ui::LicenceTab tab = ui::LicenceTab::notices);
    void close();
    void toggle();
    [[nodiscard]] bool is_open() const noexcept { return isVisible(); }
    void show_tab(ui::LicenceTab tab);
    [[nodiscard]] ui::LicenceTab tab() const noexcept { return tab_; }

    static constexpr int max_box_w = 1400;
    static constexpr int header_h = 148;
    static constexpr int tabs_h = 76;
    static constexpr int button_h = 60;
    static constexpr int done_w = 180;
    static constexpr float text_size = 20.0f;
    static constexpr int line_h = 28;

    // Geometry and state (tests).
    [[nodiscard]] juce::Rectangle<int> box_bounds() const;
    [[nodiscard]] juce::Rectangle<int> list_bounds() const;
    [[nodiscard]] juce::Rectangle<int> tab_bounds(ui::LicenceTab tab) const;
    [[nodiscard]] juce::Rectangle<int> done_bounds() const;
    [[nodiscard]] const ui::LicenceHeader& header() const noexcept { return header_; }
    [[nodiscard]] const std::vector<juce::String>& lines() const noexcept { return lines_; }
    [[nodiscard]] std::size_t columns() const noexcept { return columns_; }
    [[nodiscard]] int scroll() const noexcept { return scroll_; }
    [[nodiscard]] int max_scroll() const;
    void scroll_to(int y);
    [[nodiscard]] ui::LineRange visible_lines() const;
    // The text lines the last paint drew (only those in view).
    [[nodiscard]] std::size_t lines_drawn() const noexcept { return lines_drawn_; }

    void paint(juce::Graphics& g) override;
    void resized() override;
    void mouseDown(const juce::MouseEvent& e) override;
    void mouseDrag(const juce::MouseEvent& e) override;
    void mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel) override;
    bool keyPressed(const juce::KeyPress& key) override;

private:
    void rewrap();

    juce::String version_;
    ui::LicenceHeader header_ = ui::licence_header("");
    ui::LicenceTab tab_ = ui::LicenceTab::notices;
    std::vector<juce::String> lines_;
    std::size_t columns_ = 0;
    ui::LicenceTab wrapped_tab_ = ui::LicenceTab::notices;
    int scroll_ = 0;
    int drag_from_scroll_ = 0;
    bool dragging_list_ = false;
    std::size_t lines_drawn_ = 0;
};

} // namespace pun::app
