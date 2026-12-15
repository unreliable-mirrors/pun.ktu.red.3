// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "WindowPlacement.h"

#include <pun/platform/settings_file.hpp>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace pun::app::window_placement {

ui::Rect to_rect(const juce::Rectangle<int>& r) noexcept
{
    return {r.getX(), r.getY(), r.getWidth(), r.getHeight()};
}

juce::Rectangle<int> to_juce(const ui::Rect& r) noexcept
{
    return {r.x, r.y, r.w, r.h};
}

Monitors monitors()
{
    Monitors m;
    const auto& displays = juce::Desktop::getInstance().getDisplays().displays;
    for (const auto& d : displays) {
        if (d.isMain) {
            m.primary = m.work_areas.size();
        }
        m.work_areas.push_back(to_rect(d.userBounds.getSmallestIntegerContainer()));
    }
    return m;
}

ui::window::Frame frame_of(const juce::Component& window)
{
    if (const auto* peer = window.getPeer()) {
        if (const auto f = peer->getFrameSizeIfPresent()) {
            if (f->getTop() > 0) { // a native frame (none in full-screen)
                return {f->getTop(), f->getLeft(), f->getBottom(), f->getRight()};
            }
        }
    }
    return {31, 8, 8, 8}; // a Windows 11 frame at 100%, its invisible borders included
}

void place_fitted(juce::ResizableWindow& window, int width, int height, const juce::Component* beside)
{
    const auto m = monitors();
    if (m.work_areas.empty()) {
        window.centreWithSize(width, height);
        return;
    }
    const auto frame = frame_of(window);
    std::size_t monitor = m.primary;
    if (beside != nullptr && beside->isOnDesktop()) {
        monitor = ui::window::monitor_for(to_rect(beside->getScreenBounds()), {}, m.work_areas, m.primary);
    }
    window.setBounds(to_juce(ui::window::fit_centred(width, height, frame, m.work_areas[monitor])));
}

void place_restored(juce::ResizableWindow& window, const std::optional<ui::Rect>& saved, int width, int height)
{
    const auto m = monitors();
    window.setBounds(
        to_juce(ui::window::restore_bounds(saved, width, height, frame_of(window), m.work_areas, m.primary)));
}

namespace {

bool real_modifiers = true; // message thread only

enum class RealKey { alt, ctrl };

bool real_key_down(RealKey key) noexcept
{
#if defined(_WIN32)
    return real_modifiers && (GetKeyState(key == RealKey::alt ? VK_MENU : VK_CONTROL) & 0x8000) != 0;
#else
    (void)key; // elsewhere JUCE's modifiers alone
    return false;
#endif
}

} // namespace

void read_real_modifiers(bool read) noexcept
{
    real_modifiers = read;
}

bool is_fullscreen_key(const juce::KeyPress& key) noexcept
{
    const auto mods = key.getModifiers();
    // JUCE reads the modifiers when it handles the key (GetAsyncKeyState):
    // on a busy message thread a quick Alt+Enter arrives after Alt went up
    // and reads as Enter. GetKeyState is the state as of this key's message.
    const bool alt = mods.isAltDown() || real_key_down(RealKey::alt);
    // AltGr is Ctrl+Alt to Windows (JUCE reports it as Alt alone).
    const bool ctrl = mods.isCtrlDown() || real_key_down(RealKey::ctrl);
    return ui::window::toggles_fullscreen(key.getKeyCode() == juce::KeyPress::returnKey, alt, ctrl);
}

bool is_window_key(const juce::KeyPress& key) noexcept
{
    const auto mods = key.getModifiers();
    const bool alt = mods.isAltDown() || real_key_down(RealKey::alt); // as is_fullscreen_key
    const bool ctrl = mods.isCtrlDown() || real_key_down(RealKey::ctrl);
    return ui::window::is_window_key(key.getKeyCode() == juce::KeyPress::returnKey,
                                     key.getKeyCode() == juce::KeyPress::F4Key, alt, ctrl);
}

FullScreen::~FullScreen()
{
    if (on_ && juce::Desktop::getInstance().getKioskModeComponent() == &window_) {
        juce::Desktop::getInstance().setKioskModeComponent(nullptr, false);
    }
}

void FullScreen::set(bool on, bool maximised_under)
{
    if (on == on_) {
        return;
    }
    auto& desktop = juce::Desktop::getInstance();
    if (on) {
        // Out of maximised first, so the bounds kept under the full-screen
        // window are the restored ones; maximised again on leaving.
        maximised_under_ = maximised_under || window_.isFullScreen();
        if (window_.isFullScreen()) {
            window_.setFullScreen(false);
        }
        restored_ = window_.getBounds();
        on_ = true;
        desktop.setKioskModeComponent(&window_, false); // on the monitor the window is on
    } else {
        on_ = false;
        if (desktop.getKioskModeComponent() == &window_) {
            desktop.setKioskModeComponent(nullptr, false); // the frame back, the bounds restored
        }
        window_.setBounds(restored_);
        if (maximised_under_) {
            window_.setFullScreen(true); // JUCE's name for maximised with a title bar
        }
        maximised_under_ = false;
    }
}

ui::window::State FullScreen::state()
{
    ui::window::State s;
    if (on_) {
        s.bounds = to_rect(restored_);
        s.maximised = maximised_under_;
        s.fullscreen = true;
        return s;
    }
    // "fs x y w h" or "x y w h": the restored bounds, kept by the window
    // while it is maximised or minimised.
    auto tokens = juce::StringArray::fromTokens(window_.getWindowStateAsString(), false);
    tokens.removeEmptyStrings();
    s.maximised = tokens.size() > 0 && tokens[0] == "fs";
    const int first = s.maximised ? 1 : 0;
    if (tokens.size() >= first + 4) {
        s.bounds = {tokens[first].getIntValue(), tokens[first + 1].getIntValue(), tokens[first + 2].getIntValue(),
                    tokens[first + 3].getIntValue()};
    } else {
        s.bounds = to_rect(window_.getBounds());
    }
    return s;
}

std::optional<ui::window::State> load_state(const juce::File& file)
{
    const auto xml = platform::SettingsFile(file).load();
    if (xml == nullptr || !xml->hasTagName("WINDOW")) {
        return std::nullopt;
    }
    ui::window::State s;
    s.bounds = {xml->getIntAttribute("x"), xml->getIntAttribute("y"), xml->getIntAttribute("w"),
                xml->getIntAttribute("h")};
    if (s.bounds.empty()) {
        return std::nullopt;
    }
    s.maximised = xml->getBoolAttribute("maximised", false);
    s.fullscreen = xml->getBoolAttribute("fullscreen", false);
    return s;
}

bool save_state(const juce::File& file, const ui::window::State& state)
{
    juce::XmlElement xml("WINDOW");
    xml.setAttribute("x", state.bounds.x);
    xml.setAttribute("y", state.bounds.y);
    xml.setAttribute("w", state.bounds.w);
    xml.setAttribute("h", state.bounds.h);
    xml.setAttribute("maximised", state.maximised);
    xml.setAttribute("fullscreen", state.fullscreen);
    (void)file.getParentDirectory().createDirectory();
    return platform::SettingsFile(file).save(xml);
}

} // namespace pun::app::window_placement
