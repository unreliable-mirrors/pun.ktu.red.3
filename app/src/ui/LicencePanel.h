// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// ABOUT... (issue #401, ADR 0421), grown out of LICENCE... (issue #210, ADR
// 0241): one panel for what the app is, which build is running, who and what
// made it, the credits the installed voices ask for, and the AGPLv3's
// Appropriate Legal Notices. Stage-styled like MAPPINGS... (0167: the
// frame's colours, OCR A, big targets, never an OS dialog). It covers the
// frame under the top bar (opaque: the blocks under it don't paint).
//
// - The header: pun.ktu.red/3 and the version.
// - The tabs ABOUT, VOICES, THIRD-PARTY NOTICES, CONTENT LICENCE and AGPLv3,
//   and DONE. A tap acts on the press.
//   - ABOUT: the copyright, the AGPLv3 / NO WARRANTY line, the source and
//     the tag; BUILD, RUNNING (read when the tab is shown), CREDITS (the
//     table THIRD-PARTY NOTICES' index is made from) and LINKS. Under it the
//     keys COPY (BUILD and RUNNING to the clipboard), WEBSITE, SOURCE,
//     DISCUSSIONS and ITCH.IO (each opens in the browser).
//   - VOICES: each installed NEURAL voice with its licence status, licence,
//     credit and model page link (read when the tab is shown); under it GET
//     VOICES... and LICENCE TEXTS, which shows each voice's full licence
//     text, its conditions of use, instead (VOICE LIST goes back; #403).
//   - The three licence tabs: texts compiled into the exe (works offline).
// - Each text is wrapped to the width once (OCR A is monospaced) and only
//   the lines in view are drawn, each from the text image cache.
// - It scrolls: the wheel, a drag on the text, Up / Down, Page Up / Page
//   Down, Home / End; Left / Right (or Tab) change the tab; DONE, Esc and
//   Enter close it. It takes the keys while shown (nothing plays under it).
// - Opened from the logo menu's ABOUT... or by the app actions "about" (on
//   ABOUT) and "licence" (on AGPLv3), learnable by those names.
//
// The texts, tabs and wrapping are pun/ui/about_view.hpp's and
// pun/ui/licence_view.hpp's.

#include <pun/ui/about_view.hpp>
#include <pun/ui/licence_view.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace pun::app {

// The texts compiled into the exe (BinaryData): THIRD-PARTY-NOTICES,
// CONTENT-LICENSE and LICENSE (the AGPLv3), UTF-8; "" for ABOUT and VOICES
// (made, not compiled in).
[[nodiscard]] std::string_view licence_text(ui::LicenceTab tab);

class LicencePanel final : public juce::Component {
public:
    LicencePanel();

    // DONE, Esc or Enter: the panel is closed (the frame takes the keys back).
    std::function<void()> on_close;
    // A link key: the URL to open in the browser.
    std::function<void(const std::string& url)> on_open_url;
    // COPY: the text for the clipboard.
    std::function<void(const std::string& text)> on_copy;
    // VOICES' GET VOICES...: the panel closes first.
    std::function<void()> on_get_voices;
    // What is running (ABOUT's RUNNING) and the installed NEURAL voices
    // (VOICES), read each time the tab is shown. Unset: none.
    std::function<ui::RunningInfo()> running_info;
    std::function<std::vector<ui::VoiceCredit>()> list_voices;

    // The app's version, for the header ("3.0.1").
    void set_version(const juce::String& version);
    // What this build is (ABOUT's BUILD); the version too.
    void set_build(ui::BuildInfo build);
    // Shows the panel on `tab` at the top of its text.
    void open(ui::LicenceTab tab = ui::LicenceTab::about);
    void close();
    void toggle();
    [[nodiscard]] bool is_open() const noexcept { return isVisible(); }
    void show_tab(ui::LicenceTab tab);
    [[nodiscard]] ui::LicenceTab tab() const noexcept { return tab_; }

    static constexpr int max_box_w = 1400;
    static constexpr int header_h = 64;
    static constexpr int tabs_h = 76;
    static constexpr int button_h = 60;
    static constexpr int footer_h = 76; // ABOUT's and VOICES' keys
    static constexpr int done_w = 180;
    static constexpr float text_size = 20.0f;
    static constexpr int line_h = 28;

    // Geometry and state (tests).
    [[nodiscard]] juce::Rectangle<int> box_bounds() const;
    [[nodiscard]] juce::Rectangle<int> list_bounds() const;
    [[nodiscard]] juce::Rectangle<int> tab_bounds(ui::LicenceTab tab) const;
    [[nodiscard]] juce::Rectangle<int> done_bounds() const;
    // ABOUT's keys; empty on another tab.
    [[nodiscard]] juce::Rectangle<int> key_bounds(ui::AboutKey key) const;
    // VOICES' GET VOICES...; empty on another tab.
    [[nodiscard]] juce::Rectangle<int> get_voices_bounds() const;
    // VOICES' LICENCE TEXTS / VOICE LIST (issue #403): the voices' full
    // licence texts instead of their list, and back; empty on another tab.
    [[nodiscard]] juce::Rectangle<int> texts_key_bounds() const;
    [[nodiscard]] bool showing_licence_texts() const noexcept { return licence_texts_; }
    void show_licence_texts(bool on);
    [[nodiscard]] const ui::LicenceHeader& header() const noexcept { return header_; }
    [[nodiscard]] const ui::BuildInfo& build() const noexcept { return build_; }
    [[nodiscard]] const std::vector<juce::String>& lines() const noexcept { return lines_; }
    [[nodiscard]] std::size_t voice_count() const noexcept { return voices_.size(); }
    [[nodiscard]] bool copied() const noexcept { return copied_; }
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
    [[nodiscard]] bool has_footer() const noexcept;
    [[nodiscard]] juce::Rectangle<int> footer_bounds() const;
    // ABOUT's and VOICES' texts made again (what runs, the voices).
    void refresh();
    void rewrap(bool force = false);
    [[nodiscard]] std::string_view text_of(ui::LicenceTab tab) const;
    void press_key(ui::AboutKey key);

    ui::LicenceHeader header_ = ui::licence_header("");
    ui::BuildInfo build_;
    ui::RunningInfo running_;
    std::vector<ui::VoiceCredit> voices_;
    std::string about_text_;
    std::string voices_text_;
    std::string voice_texts_;   // VOICES' licence texts (issue #403)
    bool licence_texts_ = false; // VOICES shows them
    std::string notices_text_; // the file with its index from the credits table
    ui::LicenceTab tab_ = ui::LicenceTab::about;
    std::vector<juce::String> lines_;
    std::size_t columns_ = 0;
    ui::LicenceTab wrapped_tab_ = ui::LicenceTab::about;
    int scroll_ = 0;
    int drag_from_scroll_ = 0;
    bool dragging_list_ = false;
    bool copied_ = false;
    std::size_t lines_drawn_ = 0;
};

} // namespace pun::app
