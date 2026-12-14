// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// CHOP's 16 steps in the TRACK FX tab (issue #338). See chop_steps.hpp.

#include <pun/ui/chop_steps.hpp>

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace pun::ui {

using engine::ChopEffect;

namespace {

std::uint16_t with_step(std::uint16_t steps, std::size_t step, bool on) noexcept
{
    const unsigned bit = 1u << step;
    return static_cast<std::uint16_t>(on ? steps | bit : steps & ~bit);
}

} // namespace

ChopGridLayout layout_chop_grid(const Rect& area, int rows) noexcept
{
    ChopGridLayout g;
    if (area.empty() || rows < 1) {
        return g;
    }
    const int n = static_cast<int>(chop_steps);
    g.columns = (n + rows - 1) / rows;
    const int gap = (area.w - (g.columns - 1) * 4) / g.columns >= chop::wide_w ? 4 : 2;
    const int row_h = area.h / rows;
    int narrowest = area.w;
    for (int i = 0; i < n; ++i) {
        const int c = i % g.columns;
        const int x0 = area.x + c * (area.w + gap) / g.columns; // the pixels left over spread out
        const int x1 = area.x + (c + 1) * (area.w + gap) / g.columns - gap;
        const int y = area.y + (i / g.columns) * row_h;
        const auto k = static_cast<std::size_t>(i);
        g.cell[k] = Rect{x0, y, x1 - x0, row_h - chop::tick_room};
        g.tick[k] = Rect{x0, g.cell[k].bottom() + 1, x1 - x0, chop::tick_h};
        narrowest = std::min(narrowest, x1 - x0);
    }
    g.paint = narrowest >= chop::paint_w;
    return g;
}

std::optional<std::size_t> chop_step_at(const ChopGridLayout& g, int x, int y) noexcept
{
    if (g.empty()) {
        return std::nullopt;
    }
    const int n = static_cast<int>(chop_steps);
    int col = 0;
    while (col + 1 < g.columns && x >= g.cell[static_cast<std::size_t>(col + 1)].x) {
        ++col;
    }
    int row = 0;
    while ((row + 1) * g.columns < n && y >= g.cell[static_cast<std::size_t>((row + 1) * g.columns)].y) {
        ++row;
    }
    return static_cast<std::size_t>(std::min(row * g.columns + col, n - 1));
}

ChopView chop_view(const engine::FxSlotStatus& slot, const engine::FxPlayingStep& now, std::uint32_t beats_per_bar,
                   std::optional<int> mod_pattern, std::optional<int> mod_rate) noexcept
{
    ChopView v;
    v.own = ChopEffect::steps_of(slot.params);
    v.playing = v.own;
    v.pattern = ChopEffect::pattern_of(slot.params);
    v.step = slot.on ? std::clamp(static_cast<int>(now.step), -1, ChopEffect::step_count - 1) : -1;
    if (mod_pattern) {
        v.modulated = true;
        v.pattern = std::clamp(*mod_pattern, 0, ChopEffect::pattern_count - 1);
        v.playing = v.step >= 0                                ? now.steps // the engine's word for it
                    : v.pattern == ChopEffect::pattern_user ? ChopEffect::user_steps_of(slot.params)
                                                               : ChopEffect::preset_steps(v.pattern);
    }
    const int rate = std::clamp(mod_rate.value_or(ChopEffect::rate_of(slot.params)), 0, ChopEffect::rate_count - 1);
    v.loop = std::min(ChopEffect::loop_steps(rate, beats_per_bar), ChopEffect::step_count);
    v.beat_steps = static_cast<int>(std::lround(1.0 / ChopEffect::rate_beats(rate)));
    return v;
}

std::uint16_t ChopPainter::press(const ChopGridLayout& grid, std::uint16_t steps, int x, int y) noexcept
{
    const auto step = chop_step_at(grid, x, y);
    down_ = step.has_value();
    if (!down_) {
        return steps;
    }
    on_ = (steps >> *step & 1u) == 0;
    x_ = x;
    y_ = y;
    return with_step(steps, *step, on_);
}

std::uint16_t ChopPainter::drag(const ChopGridLayout& grid, std::uint16_t steps, int x, int y) noexcept
{
    if (!down_ || grid.empty()) {
        return steps;
    }
    // Points along the way, closer than a step is wide.
    const int n = std::max(std::abs(x - x_), std::abs(y - y_)) / 8 + 1;
    for (int k = 1; k <= n; ++k) {
        if (const auto step = chop_step_at(grid, x_ + (x - x_) * k / n, y_ + (y - y_) * k / n)) {
            steps = with_step(steps, *step, on_);
        }
    }
    x_ = x;
    y_ = y;
    return steps;
}

std::string chop_pattern_short(int pattern)
{
    return std::string(ChopEffect::pattern_name(pattern)).substr(0, 5);
}

} // namespace pun::ui
