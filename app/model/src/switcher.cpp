// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/ui/switcher.hpp>

namespace pun::ui {

void Switcher::press(Tab tab, double now_ms, Source source) noexcept
{
    if (held_ == tab) {
        return; // OS key repeat (or the same tab pressed a second way)
    }
    held_ = tab;
    held_since_ms_ = now_ms;
    held_by_ = source;
}

void Switcher::release(Tab tab, double now_ms) noexcept
{
    if (held_ != tab) {
        return; // not the press in progress
    }
    if (now_ms - held_since_ms_ < hold_ms) {
        latched_ = tab; // a tap latches
    }
    held_.reset(); // a hold was a peek: back to the latched tab
}

void Switcher::situation_changed() noexcept
{
    latched_ = Tab::context;
}

std::string_view context_name(const Situation& situation) noexcept
{
    if (situation.view == View::scenes) {
        return "SONG CHAIN";
    }
    return situation.has_sound ? "CLIP BAR" : "RECENT SOUNDS";
}

std::string_view tab_name(Tab tab, const Situation& situation) noexcept
{
    switch (tab) {
    case Tab::context: return context_name(situation);
    case Tab::track_fx: return "TRACK FX";
    case Tab::modulators: return "MODULATORS";
    case Tab::master: return "MASTER";
    }
    return {};
}

std::string_view tab_action_name(Tab tab) noexcept
{
    switch (tab) {
    case Tab::context: return "tab_context";
    case Tab::track_fx: return "tab_track_fx";
    case Tab::modulators: return "tab_modulators";
    case Tab::master: return "tab_master";
    }
    return {};
}

std::optional<Tab> parse_tab_action(std::string_view name) noexcept
{
    for (std::size_t i = 0; i < tab_count; ++i) {
        if (name == tab_action_name(static_cast<Tab>(i))) {
            return static_cast<Tab>(i);
        }
    }
    return std::nullopt;
}

} // namespace pun::ui
