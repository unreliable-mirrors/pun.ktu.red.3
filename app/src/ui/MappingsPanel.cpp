// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "MappingsPanel.h"

#include "TextCache.h"
#include "Theme.h"
#include "WindowPlacement.h"

#include <algorithm>

namespace pun::app {

namespace {

juce::String str(std::string_view s)
{
    return juce::String(juce::CharPointer_UTF8(s.data()), s.size());
}

void text(juce::Graphics& g, const juce::String& s, juce::Rectangle<int> r, juce::Colour c, float size,
          juce::Justification just = juce::Justification::centredLeft)
{
    g.setColour(c);
    g.setFont(theme::font(size));
    text_cache::draw_fitted(g, s, r, just, 1, 0.75f, c);
}

constexpr int pad = 24;

} // namespace

MappingsPanel::MappingsPanel()
{
    setVisible(false);
    setOpaque(true);
    setWantsKeyboardFocus(true);
    setInterceptsMouseClicks(true, false);
}

void MappingsPanel::open(const engine::Mapping* mapping)
{
    mapping_ = mapping;
    armed_ = false;
    reveal_.clear();
    scroll_ = 0;
    rebuild();
    setVisible(true);
    toFront(false);
    grabKeyboardFocus();
    repaint();
}

void MappingsPanel::close()
{
    if (!isVisible()) {
        return;
    }
    armed_ = false;
    setVisible(false);
    if (on_close) {
        on_close();
    }
}

void MappingsPanel::set_mapping(const engine::Mapping* mapping)
{
    mapping_ = mapping;
    if (isVisible()) {
        rebuild();
        repaint();
    }
}

void MappingsPanel::tick(double now_ms)
{
    now_ms_ = now_ms;
    if (armed_ && now_ms >= arm_until_ms_) {
        armed_ = false;
        repaint();
    }
    if (!reveal_.empty() && now_ms >= reveal_until_ms_) {
        reveal_.clear();
        repaint();
    }
}

void MappingsPanel::reveal(std::string_view control)
{
    if (!isVisible()) {
        return;
    }
    // The row the control resolves to: its own, else the pattern's.
    std::string row_control(control);
    if (mapping_ != nullptr) {
        if (const auto* b = ui::resolve_binding(*mapping_, control)) {
            row_control = b->control;
        }
    }
    for (const auto& item : items_) {
        const bool learned = item.kind == Item::Kind::learned;
        if (!learned && item.kind != Item::Kind::builtin) {
            continue;
        }
        const auto& row = learned ? list_.learned[item.row] : list_.defaults[item.row];
        if (row.control != row_control) {
            continue;
        }
        const int view_h = list_bounds().getHeight();
        if (item.y < scroll_ || item.y + item.h > scroll_ + view_h) {
            scroll_to(item.y - (view_h - item.h) / 2);
        }
        break;
    }
    if (reveal_ != row_control) {
        reveal_ = row_control;
        repaint();
    }
    reveal_until_ms_ = now_ms_ + reveal_ms;
}

void MappingsPanel::rebuild()
{
    list_ = mapping_ != nullptr ? ui::list_mappings(*mapping_) : ui::MappingList{};
    items_.clear();
    int y = 0;
    const auto add = [&](Item::Kind kind, std::size_t row, int h) {
        items_.push_back({kind, row, y, h});
        y += h;
    };
    if (list_.learned.empty()) {
        add(Item::Kind::none, 0, row_h);
    }
    for (std::size_t i = 0; i < list_.learned.size(); ++i) {
        add(Item::Kind::learned, i, row_h);
    }
    add(Item::Kind::heading, 0, heading_h);
    for (std::size_t i = 0; i < list_.defaults.size(); ++i) {
        add(Item::Kind::builtin, i, default_row_h);
    }
    content_h_ = y;
    scroll_to(scroll_);
}

juce::Rectangle<int> MappingsPanel::box_bounds() const
{
    const int w = std::min(max_box_w, getWidth() - 32);
    return {(getWidth() - w) / 2, 16, std::max(0, w), std::max(0, getHeight() - 32)};
}

juce::Rectangle<int> MappingsPanel::list_bounds() const
{
    auto box = box_bounds().reduced(pad, 0);
    box.removeFromTop(header_h);
    box.removeFromBottom(footer_h);
    return box;
}

juce::Rectangle<int> MappingsPanel::button_bounds(Button b) const
{
    const auto box = box_bounds();
    const int gap = 16;
    const int w = std::min(button_w, (box.getWidth() - 2 * pad - 2 * gap) / 3);
    const int y = box.getBottom() - 12 - button_h;
    switch (b) {
    case Button::clear: return {box.getX() + pad, y, w, button_h};
    case Button::reset: return {box.getX() + pad + w + gap, y, w, button_h};
    case Button::done: return {box.getRight() - pad - w, y, w, button_h};
    }
    return {};
}

int MappingsPanel::max_scroll() const
{
    return std::max(0, content_h_ - list_bounds().getHeight());
}

void MappingsPanel::scroll_to(int y)
{
    const int s = std::clamp(y, 0, max_scroll());
    if (s != scroll_) {
        scroll_ = s;
        repaint();
    }
}

juce::Rectangle<int> MappingsPanel::item_bounds(const Item& item) const
{
    const auto list = list_bounds();
    return {list.getX(), list.getY() + item.y - scroll_, list.getWidth() - 12, item.h};
}

juce::Rectangle<int> MappingsPanel::forget_bounds(std::size_t learned_row) const
{
    for (const auto& item : items_) {
        if (item.kind == Item::Kind::learned && item.row == learned_row) {
            const auto r = item_bounds(item);
            const auto f = r.withLeft(r.getRight() - forget_w).reduced(0, 4);
            return list_bounds().contains(f) ? f : juce::Rectangle<int>();
        }
    }
    return {};
}

void MappingsPanel::resized()
{
    scroll_to(scroll_);
}

void MappingsPanel::paint(juce::Graphics& g)
{
    // Stage-styled (0167): the frame's ground, a 3 px lavender box.
    g.fillAll(theme::background);
    const auto box = box_bounds();
    g.setColour(theme::lavender);
    g.drawRect(box, 3);

    // The header: the title and what the list holds.
    auto head = box.reduced(pad, 0).removeFromTop(header_h);
    text(g, "MAPPINGS", head.removeFromTop(48).withTrimmedTop(12), theme::lavender, 30.0f);
    const auto n = list_.learned.size();
    const juce::String count = n == 0 ? juce::String("NOTHING LEARNED")
                                      : juce::String(static_cast<int>(n)) + (n == 1 ? " LEARNED BINDING" : " LEARNED BINDINGS");
    text(g, count + "  " + str("\xc2\xb7") + "  MIDI LEARN: MOVE A CONTROL TO FIND IT", head, theme::green, 16.0f);

    // The list, clipped to its area.
    const auto list = list_bounds();
    {
        juce::Graphics::ScopedSaveState save(g);
        g.reduceClipRegion(list);
        for (const auto& item : items_) {
            const auto r = item_bounds(item);
            if (r.getBottom() < list.getY() || r.getY() > list.getBottom()) {
                continue;
            }
            switch (item.kind) {
            case Item::Kind::none:
                text(g, "NOTHING LEARNED: EVERY CONTROL DOES WHAT THE DEFAULTS SAY", r.reduced(12, 0),
                     theme::dim(theme::green), 18.0f);
                break;
            case Item::Kind::heading:
                g.setColour(theme::dim(theme::green));
                g.fillRect(r.getX(), r.getBottom() - 2, r.getWidth(), 1);
                text(g, "DEFAULTS", r.withTrimmedTop(8), theme::dim(theme::lavender), 16.0f);
                break;
            case Item::Kind::learned:
            case Item::Kind::builtin: {
                const bool learned = item.kind == Item::Kind::learned;
                const auto& row = learned ? list_.learned[item.row] : list_.defaults[item.row];
                const bool lit = !reveal_.empty() && row.control == reveal_;
                auto in = r;
                if (lit) {
                    g.setColour(theme::lavender);
                    g.fillRect(in.reduced(0, 2));
                }
                const auto ink = lit ? theme::background : learned ? theme::green : theme::dim(theme::green);
                if (learned) {
                    const auto f = in.removeFromRight(forget_w).reduced(0, 4);
                    g.setColour(lit ? theme::background : theme::lavender);
                    g.drawRect(f, 2);
                    text(g, "FORGET", f.reduced(6, 0), lit ? theme::background : theme::lavender, 18.0f,
                         juce::Justification::centred);
                    in.removeFromRight(12);
                } else {
                    g.setColour(theme::dim(theme::green).withAlpha(0.15f));
                    g.fillRect(in.getX(), in.getBottom() - 1, in.getWidth(), 1);
                }
                const float size = learned ? 22.0f : 17.0f;
                text(g, str(row.control_text), in.removeFromLeft(300).reduced(12, 0), ink, size);
                text(g, str(row.action_text), in.reduced(8, 0), lit ? theme::background : learned ? theme::lavender : theme::dim(theme::lavender), size);
                break;
            }
            }
        }
    }
    // The scroll bar, when the list is longer than its area.
    if (max_scroll() > 0) {
        const auto track = juce::Rectangle<int>(list.getRight() - 6, list.getY(), 6, list.getHeight());
        g.setColour(theme::dim(theme::green));
        g.fillRect(track.withWidth(1).translated(3, 0));
        const int thumb_h = std::max(32, track.getHeight() * list.getHeight() / std::max(1, content_h_));
        const int thumb_y = track.getY() + (track.getHeight() - thumb_h) * scroll_ / std::max(1, max_scroll());
        g.setColour(theme::green);
        g.fillRect(track.getX(), thumb_y, track.getWidth(), thumb_h);
    }

    // The buttons: two-step deletes (armed: red, TAP AGAIN), DONE filled.
    const auto button = [&](Button b, const juce::String& word, const juce::String& key) {
        const auto r = button_bounds(b);
        const bool arm = armed(b);
        const bool main = b == Button::done;
        const auto colour = arm ? theme::alarm : main ? theme::green : theme::lavender;
        if (main || arm) {
            g.setColour(colour);
            g.fillRect(r);
        } else {
            g.setColour(colour);
            g.drawRect(r, 2);
        }
        const auto ink = main || arm ? theme::background : colour;
        auto t = r.reduced(8, 8);
        text(g, arm ? juce::String("TAP AGAIN") : word, t.removeFromTop(t.getHeight() - 22), ink, 24.0f,
             juce::Justification::centred);
        text(g, arm ? word : key, t, ink, 14.0f, juce::Justification::centred);
    };
    const bool none = list_.learned.empty();
    button(Button::clear, "CLEAR LEARNED", none ? juce::String("NOTHING TO CLEAR") : juce::String("KEEPS THE DEFAULTS"));
    button(Button::reset, "RESET ALL", "THE DEFAULT MAPPING");
    button(Button::done, "DONE", "ESC");
}

void MappingsPanel::press(Button b)
{
    if (b == Button::done) {
        close();
        return;
    }
    if (!armed(b)) {
        // The first tap arms it; another's arm goes.
        armed_ = true;
        arm_ = b;
        arm_until_ms_ = now_ms_ + arm_ms;
        repaint();
        return;
    }
    armed_ = false;
    repaint();
    if (mapping_ == nullptr || !on_change) {
        return;
    }
    if (b == Button::clear) {
        const auto n = ui::learned_count(*mapping_);
        on_change(ui::clear_learned(*mapping_),
                  "CLEARED " + juce::String(static_cast<int>(n)) + (n == 1 ? " LEARNED BINDING" : " LEARNED BINDINGS"));
    } else {
        on_change(ui::reset_mapping(), "RESET TO THE DEFAULT MAPPING");
    }
}

void MappingsPanel::forget(std::size_t learned_row)
{
    if (mapping_ == nullptr || learned_row >= list_.learned.size() || !on_change) {
        return;
    }
    const auto row = list_.learned[learned_row]; // the list is rebuilt by the change
    armed_ = false;
    on_change(ui::forget_control(*mapping_, row.control),
              "FORGOT " + str(row.control_text) + " " + str(ui::mapping_arrow) + " " + str(row.action_text));
}

void MappingsPanel::mouseDown(const juce::MouseEvent& e)
{
    // On the press, as every control of the instrument.
    const auto p = e.getPosition();
    dragging_list_ = false;
    for (const auto b : {Button::clear, Button::reset, Button::done}) {
        if (button_bounds(b).contains(p)) {
            press(b);
            return;
        }
    }
    for (std::size_t i = 0; i < list_.learned.size(); ++i) {
        if (forget_bounds(i).contains(p)) {
            forget(i);
            return;
        }
    }
    if (list_bounds().contains(p)) {
        dragging_list_ = true;
        drag_from_scroll_ = scroll_;
    }
}

void MappingsPanel::mouseDrag(const juce::MouseEvent& e)
{
    if (dragging_list_) {
        scroll_to(drag_from_scroll_ - e.getDistanceFromDragStartY());
    }
}

void MappingsPanel::mouseWheelMove(const juce::MouseEvent&, const juce::MouseWheelDetails& wheel)
{
    scroll_to(scroll_ - juce::roundToInt(wheel.deltaY * 240.0f));
}

bool MappingsPanel::keyPressed(const juce::KeyPress& key)
{
    if (window_placement::is_window_key(key)) {
        return false; // Alt+Enter and Alt+F4 go on to the frame (issue #374)
    }
    const int code = key.getKeyCode();
    const int page = std::max(row_h, list_bounds().getHeight() - row_h);
    if (code == juce::KeyPress::escapeKey || code == juce::KeyPress::returnKey) {
        close();
    } else if (code == juce::KeyPress::upKey) {
        scroll_to(scroll_ - row_h);
    } else if (code == juce::KeyPress::downKey) {
        scroll_to(scroll_ + row_h);
    } else if (code == juce::KeyPress::pageUpKey) {
        scroll_to(scroll_ - page);
    } else if (code == juce::KeyPress::pageDownKey) {
        scroll_to(scroll_ + page);
    } else if (code == juce::KeyPress::homeKey) {
        scroll_to(0);
    } else if (code == juce::KeyPress::endKey) {
        scroll_to(max_scroll());
    }
    return true; // every other key is eaten: nothing plays under the panel
}

} // namespace pun::app
