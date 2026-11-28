// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/ui/free_knob.hpp>

#include <algorithm>
#include <cmath>

namespace pun::ui {

namespace {
constexpr float same_epsilon = 1.0e-4f;
}

FreeKnob::FreeKnob() noexcept
{
    last_.fill(-1);
}

void FreeKnob::touch(std::string_view action)
{
    if (action != target_) {
        target_.assign(action);
    }
    written_ = false;
}

void FreeKnob::clear() noexcept
{
    target_.clear();
    written_ = false;
}

std::optional<float> FreeKnob::turn(int channel, int cc, int value)
{
    if (channel < 1 || channel > 16 || cc < 0 || cc > 127) {
        return std::nullopt;
    }
    value = std::clamp(value, 0, 127);
    auto& last = last_[static_cast<std::size_t>((channel - 1) * 128 + cc)];
    const int old = last;
    last = static_cast<std::int8_t>(value);
    if (old < 0 || old == value) {
        return std::nullopt;
    }
    return static_cast<float>(value - old) / 127.0f;
}

float FreeKnob::moved(float now, float delta) const noexcept
{
    // Reading back what it read after the last move: the value set is the
    // truer one (a lagging status, a rounded step).
    const float from = written_ && std::abs(now - read_back_) <= same_epsilon ? set_ : now;
    return std::clamp(from + delta, 0.0f, 1.0f);
}

void FreeKnob::wrote(float set, float read_back, double now_ms) noexcept
{
    written_ = true;
    set_ = set;
    read_back_ = read_back;
    used_ms_ = now_ms;
}

bool FreeKnob::tag_shown(double now_ms, bool dragging) const noexcept
{
    if (target_.empty()) {
        return false;
    }
    return dragging || (now_ms >= used_ms_ && now_ms - used_ms_ < free_knob_tag_ms);
}

int FreeKnob::cc_value(float normal) noexcept
{
    return std::clamp(static_cast<int>(std::lround(normal * 127.0f)), 0, 127);
}

} // namespace pun::ui
