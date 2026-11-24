#include <pun/ui/switcher.hpp>

namespace pun::ui {

void Switcher::press(Tab tab, double now_ms) noexcept
{
    if (held_ == tab) {
        return; // OS key repeat
    }
    held_ = tab;
    held_since_ms_ = now_ms;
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

} // namespace pun::ui
