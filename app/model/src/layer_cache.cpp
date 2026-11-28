// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "pun/ui/layer_cache.hpp"

namespace pun::ui {

void LayerPolicy::changed(double now_ms) noexcept
{
    last_change_ms_ = now_ms;
    changed_ = true;
    settled_paints_ = 0;
}

LayerUse LayerPolicy::paint(double now_ms, bool current) noexcept
{
    if (changed_ && now_ms - last_change_ms_ < layer_cool_ms) {
        settled_paints_ = 0;
        return LayerUse::direct;
    }
    if (current) {
        return LayerUse::draw;
    }
    if (settled_paints_ < layer_paints_before_make) {
        ++settled_paints_;
    }
    return settled_paints_ >= layer_paints_before_make ? LayerUse::make : LayerUse::direct;
}

bool LayerBudget::take() noexcept
{
    if (used_ >= layer_renders_per_paint) {
        return false;
    }
    ++used_;
    return true;
}

} // namespace pun::ui
