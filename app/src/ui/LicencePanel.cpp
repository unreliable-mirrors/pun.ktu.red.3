// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "LicencePanel.h"

#include "TextCache.h"
#include "Theme.h"
#include "WindowPlacement.h"

#include "PunLicence.h"

#include <algorithm>
#include <cstring>
#include <utility>

namespace pun::app {

namespace {

juce::String str(std::string_view s)
{
    return juce::String(juce::CharPointer_UTF8(s.data()), s.size());
}

void text(juce::Graphics& g, const juce::String& s, juce::Rectangle<int> r, juce::Colour c, float size,
          juce::Justification just = juce::Justification::centredLeft, int max_lines = 1)
{
    g.setColour(c);
    g.setFont(theme::font(size));
    text_cache::draw_fitted(g, s, r, just, max_lines, 0.75f, c);
}

std::string_view resource(const char* original_filename)
{
    for (int i = 0; i < PunLicence::namedResourceListSize; ++i) {
        if (std::strcmp(PunLicence::originalFilenames[i], original_filename) != 0) {
            continue;
        }
        int size = 0;
        const char* data = PunLicence::getNamedResource(PunLicence::namedResourceList[i], size);
        std::string_view s(data, data != nullptr ? static_cast<std::size_t>(size) : 0u);
        if (s.starts_with("\xef\xbb\xbf")) {
            s.remove_prefix(3); // a UTF-8 BOM
        }
        return s;
    }
    return {};
}

// A line's ink: headings (capitals, no small letters) lavender, rules dim.
juce::Colour ink_of(const juce::String& line)
{
    const auto t = line.trim();
    if (t.isEmpty()) {
        return theme::green;
    }
    if (t.containsOnly("=-_*")) {
        return theme::dim(theme::green);
    }
    bool upper = false;
    for (const auto c : t) {
        if (juce::CharacterFunctions::isLowerCase(c)) {
            return theme::green;
        }
        upper = upper || juce::CharacterFunctions::isUpperCase(c);
    }
    return upper ? theme::lavender : theme::green;
}

constexpr int pad = 24;

} // namespace

std::string_view licence_text(ui::LicenceTab tab)
{
    switch (tab) {
    case ui::LicenceTab::about:
    case ui::LicenceTab::voices: return {};
    case ui::LicenceTab::notices: return resource("THIRD-PARTY-NOTICES");
    case ui::LicenceTab::content: return resource("CONTENT-LICENSE");
    case ui::LicenceTab::agpl: return resource("LICENSE");
    }
    return {};
}

LicencePanel::LicencePanel()
{
    setVisible(false);
    setOpaque(true);
    setWantsKeyboardFocus(true);
    setInterceptsMouseClicks(true, false);
    notices_text_ = ui::notices_text(licence_text(ui::LicenceTab::notices));
}

void LicencePanel::set_version(const juce::String& version)
{
    build_.version = version.toStdString();
    header_ = ui::licence_header(build_.version);
    repaint();
}

void LicencePanel::set_build(ui::BuildInfo build)
{
    build_ = std::move(build);
    header_ = ui::licence_header(build_.version);
    repaint();
}

void LicencePanel::open(ui::LicenceTab tab)
{
    tab_ = tab;
    scroll_ = 0;
    copied_ = false;
    licence_texts_ = false;
    refresh();
    rewrap(true);
    setVisible(true);
    toFront(false);
    grabKeyboardFocus();
    repaint();
}

void LicencePanel::close()
{
    if (!isVisible()) {
        return;
    }
    setVisible(false);
    if (on_close) {
        on_close();
    }
}

void LicencePanel::toggle()
{
    if (is_open()) {
        close();
    } else {
        open(tab_);
    }
}

void LicencePanel::show_tab(ui::LicenceTab tab)
{
    if (tab == tab_ && !lines_.empty()) {
        return;
    }
    tab_ = tab;
    scroll_ = 0;
    copied_ = false;
    licence_texts_ = false;
    refresh();
    rewrap(true);
    repaint();
}

void LicencePanel::show_licence_texts(bool on)
{
    if (tab_ != ui::LicenceTab::voices || on == licence_texts_) {
        return;
    }
    licence_texts_ = on;
    scroll_ = 0;
    rewrap(true);
    repaint();
}

void LicencePanel::refresh()
{
    // Read when shown: the device or the voices may have changed since.
    if (tab_ == ui::LicenceTab::about) {
        running_ = running_info ? running_info() : ui::RunningInfo{};
        about_text_ = ui::about_text(build_, running_);
    } else if (tab_ == ui::LicenceTab::voices) {
        voices_ = list_voices ? list_voices() : std::vector<ui::VoiceCredit>{};
        voices_text_ = ui::voices_text(voices_);
        voice_texts_ = ui::voice_licence_texts(voices_);
    }
}

std::string_view LicencePanel::text_of(ui::LicenceTab tab) const
{
    switch (tab) {
    case ui::LicenceTab::about: return about_text_;
    case ui::LicenceTab::voices: return licence_texts_ ? voice_texts_ : voices_text_;
    case ui::LicenceTab::notices: return notices_text_;
    case ui::LicenceTab::content:
    case ui::LicenceTab::agpl: return licence_text(tab);
    }
    return {};
}

void LicencePanel::rewrap(bool force)
{
    // OCR A is monospaced: the width in characters, from ten of them.
    const float advance = text_cache::width(theme::font(text_size), "0000000000") / 10.0f;
    const int text_w = list_bounds().getWidth() - 12 - 2 * 12; // the scroll bar, a margin each side
    const auto columns = static_cast<std::size_t>(std::max(8, static_cast<int>(static_cast<float>(text_w) / std::max(1.0f, advance))));
    if (!force && columns == columns_ && wrapped_tab_ == tab_ && !lines_.empty()) {
        return;
    }
    columns_ = columns;
    wrapped_tab_ = tab_;
    const auto wrapped = ui::wrap_licence_text(text_of(tab_), columns_);
    lines_.clear();
    lines_.reserve(wrapped.size());
    for (const auto& l : wrapped) {
        lines_.push_back(str(l));
    }
    scroll_to(scroll_);
}

juce::Rectangle<int> LicencePanel::box_bounds() const
{
    const int w = std::min(max_box_w, getWidth() - 32);
    return {(getWidth() - w) / 2, 16, std::max(0, w), std::max(0, getHeight() - 32)};
}

juce::Rectangle<int> LicencePanel::tab_bounds(ui::LicenceTab tab) const
{
    auto row = box_bounds().reduced(pad, 0);
    row.removeFromTop(header_h);
    row = row.removeFromTop(tabs_h).withSizeKeepingCentre(row.getWidth(), button_h);
    row.removeFromRight(done_w + 24);
    const int gap = 10;
    const int n = static_cast<int>(ui::licence_tab_count);
    const int w = std::max(0, (row.getWidth() - (n - 1) * gap) / n);
    return {row.getX() + static_cast<int>(tab) * (w + gap), row.getY(), w, row.getHeight()};
}

juce::Rectangle<int> LicencePanel::done_bounds() const
{
    auto row = box_bounds().reduced(pad, 0);
    row.removeFromTop(header_h);
    row = row.removeFromTop(tabs_h).withSizeKeepingCentre(row.getWidth(), button_h);
    return row.removeFromRight(done_w);
}

bool LicencePanel::has_footer() const noexcept
{
    return tab_ == ui::LicenceTab::about || tab_ == ui::LicenceTab::voices;
}

juce::Rectangle<int> LicencePanel::footer_bounds() const
{
    if (!has_footer()) {
        return {};
    }
    auto box = box_bounds().reduced(pad, 0);
    box.removeFromBottom(8);
    return box.removeFromBottom(footer_h).withSizeKeepingCentre(box.getWidth(), button_h);
}

juce::Rectangle<int> LicencePanel::key_bounds(ui::AboutKey key) const
{
    if (tab_ != ui::LicenceTab::about) {
        return {};
    }
    const auto row = footer_bounds();
    const int gap = 12;
    const int n = static_cast<int>(ui::about_key_count);
    const int w = std::max(0, (row.getWidth() - (n - 1) * gap) / n);
    return {row.getX() + static_cast<int>(key) * (w + gap), row.getY(), w, row.getHeight()};
}

juce::Rectangle<int> LicencePanel::get_voices_bounds() const
{
    if (tab_ != ui::LicenceTab::voices) {
        return {};
    }
    return footer_bounds().withWidth(std::min(320, footer_bounds().getWidth()));
}

juce::Rectangle<int> LicencePanel::texts_key_bounds() const
{
    // Beside GET VOICES..., only with voices to read.
    if (tab_ != ui::LicenceTab::voices || voices_.empty()) {
        return {};
    }
    const auto get = get_voices_bounds();
    const auto row = footer_bounds();
    const int x = get.getRight() + 12;
    return {x, row.getY(), std::max(0, std::min(320, row.getRight() - x)), row.getHeight()};
}

juce::Rectangle<int> LicencePanel::list_bounds() const
{
    auto box = box_bounds().reduced(pad, 0);
    box.removeFromTop(header_h + tabs_h);
    box.removeFromBottom(has_footer() ? footer_h + 8 : 16);
    return box;
}

int LicencePanel::max_scroll() const
{
    const int content = static_cast<int>(lines_.size()) * line_h;
    return std::max(0, content - list_bounds().getHeight());
}

void LicencePanel::scroll_to(int y)
{
    const int s = std::clamp(y, 0, max_scroll());
    if (s != scroll_) {
        scroll_ = s;
        repaint();
    }
}

ui::LineRange LicencePanel::visible_lines() const
{
    return ui::visible_licence_lines(lines_.size(), line_h, list_bounds().getHeight(), scroll_);
}

void LicencePanel::resized()
{
    if (isVisible() || !lines_.empty()) {
        rewrap();
    }
    scroll_to(scroll_);
}

void LicencePanel::paint(juce::Graphics& g)
{
    // Stage-styled (0167): the frame's ground, a 3 px lavender box.
    g.fillAll(theme::background);
    const auto box = box_bounds();
    g.setColour(theme::lavender);
    g.drawRect(box, 3);

    // The header: what this is (the rest is ABOUT's).
    auto head = box.reduced(pad, 0).removeFromTop(header_h);
    head.removeFromTop(10);
    text(g, str(header_.title), head.removeFromTop(46), theme::lavender, 32.0f);

    // The tabs (the shown one filled) and DONE.
    for (std::size_t i = 0; i < ui::licence_tab_count; ++i) {
        const auto t = static_cast<ui::LicenceTab>(i);
        const auto r = tab_bounds(t);
        const bool on = t == tab_;
        g.setColour(theme::lavender);
        if (on) {
            g.fillRect(r);
        } else {
            g.drawRect(r, 2);
        }
        text(g, str(ui::licence_tab_label(t)), r.reduced(8, 2), on ? theme::background : theme::lavender, 20.0f,
             juce::Justification::centred, 2);
    }
    {
        auto r = done_bounds();
        g.setColour(theme::green);
        g.fillRect(r);
        auto t = r.reduced(8, 4);
        text(g, "DONE", t.removeFromTop(t.getHeight() - 16), theme::background, 24.0f, juce::Justification::centred);
        text(g, "ESC", t, theme::background, 13.0f, juce::Justification::centred);
    }

    // ABOUT's keys (COPY filled green, the links outlined), VOICES' GET VOICES....
    for (std::size_t i = 0; tab_ == ui::LicenceTab::about && i < ui::about_key_count; ++i) {
        const auto k = static_cast<ui::AboutKey>(i);
        const auto r = key_bounds(k);
        const bool copy = k == ui::AboutKey::copy;
        g.setColour(theme::green);
        if (copy) {
            g.fillRect(r);
        } else {
            g.drawRect(r, 2);
        }
        const auto label = copy && copied_ ? juce::String("COPIED") : str(ui::about_key_label(k));
        text(g, label, r.reduced(8, 2), copy ? theme::background : theme::green, 22.0f, juce::Justification::centred);
    }
    if (tab_ == ui::LicenceTab::voices) {
        const auto r = get_voices_bounds();
        g.setColour(theme::green);
        g.fillRect(r);
        text(g, "GET VOICES...", r.reduced(8, 2), theme::background, 22.0f, juce::Justification::centred);
        if (const auto t = texts_key_bounds(); !t.isEmpty()) {
            g.setColour(theme::green);
            g.drawRect(t, 2);
            text(g, str(licence_texts_ ? ui::voice_list_key_label : ui::voice_texts_key_label), t.reduced(8, 2),
                 theme::green, 22.0f, juce::Justification::centred);
        }
    }

    // The text: only the lines in view, each a cached image.
    const auto list = list_bounds();
    g.setColour(theme::dim(theme::green));
    g.fillRect(list.getX(), list.getY() - 1, list.getWidth(), 1);
    if (has_footer()) {
        g.fillRect(list.getX(), list.getBottom(), list.getWidth(), 1);
    }
    lines_drawn_ = 0;
    {
        juce::Graphics::ScopedSaveState save(g);
        g.reduceClipRegion(list);
        g.setFont(theme::font(text_size));
        const auto range = visible_lines();
        const float x = static_cast<float>(list.getX() + 12);
        const float w = static_cast<float>(list.getWidth() - 12 - 2 * 12);
        const auto line_area = [&](std::size_t i) {
            const auto y = static_cast<float>(list.getY() + static_cast<int>(i) * line_h - scroll_);
            return juce::Rectangle<float>(x, y, w, static_cast<float>(line_h));
        };
        for (std::size_t i = range.first; i < range.end; ++i) {
            if (lines_[i].isEmpty()) {
                continue;
            }
            text_cache::draw(g, lines_[i], line_area(i), juce::Justification::centredLeft, false, ink_of(lines_[i]));
            ++lines_drawn_;
        }
        // The lines just out of view, made ahead (the frame's tick warms
        // them), so a scroll by a line or two draws from the cache.
        const auto ahead = [&](std::size_t i) {
            if (i < lines_.size() && lines_[i].isNotEmpty()) {
                text_cache::prepare(g, lines_[i], line_area(i), juce::Justification::centredLeft, false,
                                    ink_of(lines_[i]));
            }
        };
        for (std::size_t k = 1; k <= 3; ++k) {
            ahead(range.end + k - 1);
            if (range.first >= k) {
                ahead(range.first - k);
            }
        }
    }
    // The scroll bar, when the text is longer than its area.
    if (max_scroll() > 0) {
        const int content = static_cast<int>(lines_.size()) * line_h;
        const auto track = juce::Rectangle<int>(list.getRight() - 6, list.getY(), 6, list.getHeight());
        g.setColour(theme::dim(theme::green));
        g.fillRect(track.withWidth(1).translated(3, 0));
        const int thumb_h = std::max(32, track.getHeight() * list.getHeight() / std::max(1, content));
        const int thumb_y = track.getY() + (track.getHeight() - thumb_h) * scroll_ / std::max(1, max_scroll());
        g.setColour(theme::green);
        g.fillRect(track.getX(), thumb_y, track.getWidth(), thumb_h);
    }
}

void LicencePanel::press_key(ui::AboutKey key)
{
    if (key == ui::AboutKey::copy) {
        running_ = running_info ? running_info() : running_;
        if (on_copy) {
            on_copy(ui::about_copy_text(build_, running_));
        }
        copied_ = true;
        repaint();
        return;
    }
    if (on_open_url) {
        on_open_url(std::string(ui::about_key_url(key)));
    }
}

void LicencePanel::mouseDown(const juce::MouseEvent& e)
{
    // On the press, as every control of the instrument.
    const auto p = e.getPosition();
    dragging_list_ = false;
    if (done_bounds().contains(p)) {
        close();
        return;
    }
    for (std::size_t i = 0; i < ui::licence_tab_count; ++i) {
        const auto t = static_cast<ui::LicenceTab>(i);
        if (tab_bounds(t).contains(p)) {
            show_tab(t);
            return;
        }
    }
    for (std::size_t i = 0; i < ui::about_key_count; ++i) {
        const auto k = static_cast<ui::AboutKey>(i);
        if (key_bounds(k).contains(p)) {
            press_key(k);
            return;
        }
    }
    if (get_voices_bounds().contains(p)) {
        const auto get = on_get_voices; // close() may lead to this panel's owner changing it
        close();
        if (get) {
            get();
        }
        return;
    }
    if (texts_key_bounds().contains(p)) {
        show_licence_texts(!licence_texts_);
        return;
    }
    if (list_bounds().contains(p)) {
        dragging_list_ = true;
        drag_from_scroll_ = scroll_;
    }
}

void LicencePanel::mouseDrag(const juce::MouseEvent& e)
{
    if (dragging_list_) {
        scroll_to(drag_from_scroll_ - e.getDistanceFromDragStartY());
    }
}

void LicencePanel::mouseWheelMove(const juce::MouseEvent&, const juce::MouseWheelDetails& wheel)
{
    scroll_to(scroll_ - juce::roundToInt(wheel.deltaY * 240.0f));
}

bool LicencePanel::keyPressed(const juce::KeyPress& key)
{
    if (window_placement::is_window_key(key)) {
        return false; // Alt+Enter and Alt+F4 go on to the frame (issue #374)
    }
    const int code = key.getKeyCode();
    const int page = std::max(line_h, list_bounds().getHeight() - line_h);
    if (code == juce::KeyPress::escapeKey || code == juce::KeyPress::returnKey) {
        close();
    } else if (code == juce::KeyPress::upKey) {
        scroll_to(scroll_ - line_h);
    } else if (code == juce::KeyPress::downKey) {
        scroll_to(scroll_ + line_h);
    } else if (code == juce::KeyPress::pageUpKey) {
        scroll_to(scroll_ - page);
    } else if (code == juce::KeyPress::pageDownKey) {
        scroll_to(scroll_ + page);
    } else if (code == juce::KeyPress::homeKey) {
        scroll_to(0);
    } else if (code == juce::KeyPress::endKey) {
        scroll_to(max_scroll());
    } else if (code == juce::KeyPress::leftKey || (code == juce::KeyPress::tabKey && key.getModifiers().isShiftDown())) {
        show_tab(ui::next_licence_tab(tab_, -1));
    } else if (code == juce::KeyPress::rightKey || code == juce::KeyPress::tabKey) {
        show_tab(ui::next_licence_tab(tab_, 1));
    }
    return true; // every other key is eaten: nothing plays under the panel
}

} // namespace pun::app
