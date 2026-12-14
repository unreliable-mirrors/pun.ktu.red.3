// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// CHOP's 16 steps in the TRACK FX tab (issue #338; ADR 0369, 0387): where
// they are, what they show and how a press and drag paints them. Plain, unit
// tested without a window; the app's ChopGrid (app/src/ui/TrackFx) draws it.
//
// - In the slot: two rows of 8. Where a step is at least chop::paint_w wide
//   a touch paints there; narrower (a 1280 window) a touch opens the big
//   steps, where a step is finger-sized.
// - The big steps (TrackFxUi::Mode::steps): one row of 16 across the tab,
//   the patterns over them.
//
// Message thread only.

#include <pun/engine/chop_effect.hpp>
#include <pun/engine/effect.hpp>
#include <pun/engine/fx_chain.hpp>
#include <pun/ui/frame_layout.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

namespace pun::ui {

inline constexpr std::size_t chop_steps = static_cast<std::size_t>(engine::ChopEffect::step_count);

namespace chop {
inline constexpr int paint_w = 28;  // a step at least this wide is painted where it is
inline constexpr int wide_w = 40;   // from here 4 px between the steps (2 below)
inline constexpr int tick_h = 3;    // a beat's mark under its step
inline constexpr int tick_room = 5; // a row's height less its cells': the mark and a pixel either side
} // namespace chop

struct ChopGridLayout {
    std::array<Rect, chop_steps> cell{};
    std::array<Rect, chop_steps> tick{}; // under the cell, for a step on a beat
    int columns = 0;
    bool paint = false; // the steps are wide enough to paint here
    [[nodiscard]] bool empty() const noexcept { return columns == 0; }
};
// 16 steps in `rows` rows (1 or 2) filling `area`.
[[nodiscard]] ChopGridLayout layout_chop_grid(const Rect& area, int rows) noexcept;
// The step at a point, the nearest one outside them (and in the gaps); none
// without a grid.
[[nodiscard]] std::optional<std::size_t> chop_step_at(const ChopGridLayout& grid, int x, int y) noexcept;

// What the steps show: the player's own pattern (USER's steps, or the
// preset's) and the one playing, another one while a modulator moves
// PATTERN.
struct ChopView {
    std::uint16_t own = 0;     // bit k = step k + 1, as the engine's
    std::uint16_t playing = 0; // the same as own unless modulated
    bool modulated = false;    // a modulator is on PATTERN
    int pattern = 0;           // the pattern playing: 0 USER, 1..8
    int step = -1;             // the one sounding now; -1: none (OFF, BYPASS)
    int loop = 16;             // how many of them play (under 16 in some meters and rates)
    int beat_steps = 4;        // steps in a beat: a mark under each beat's first
    friend bool operator==(const ChopView&, const ChopView&) = default;

    [[nodiscard]] bool owns(std::size_t step_index) const noexcept { return (own >> step_index & 1u) != 0; }
    [[nodiscard]] bool plays(std::size_t step_index) const noexcept { return (playing >> step_index & 1u) != 0; }
    [[nodiscard]] bool used(std::size_t step_index) const noexcept { return static_cast<int>(step_index) < loop; }
    [[nodiscard]] bool on_beat(std::size_t step_index) const noexcept
    {
        return beat_steps > 0 && static_cast<int>(step_index) % beat_steps == 0;
    }
};
// `now`: Engine::track_fx_step. `mod_pattern`, `mod_rate`: the choice a
// modulator has PATTERN or RATE on now (none: not modulated).
[[nodiscard]] ChopView chop_view(const engine::FxSlotStatus& slot, const engine::FxPlayingStep& now,
                                 std::uint32_t beats_per_bar, std::optional<int> mod_pattern = std::nullopt,
                                 std::optional<int> mod_rate = std::nullopt) noexcept;

// A press and drag on the steps: the press turns the step under it over,
// and a drag gives every step it passes the same on or off, also those a
// fast swipe jumps over. The pattern in and out, as bits.
class ChopPainter {
public:
    [[nodiscard]] std::uint16_t press(const ChopGridLayout& grid, std::uint16_t steps, int x, int y) noexcept;
    [[nodiscard]] std::uint16_t drag(const ChopGridLayout& grid, std::uint16_t steps, int x, int y) noexcept;
    void release() noexcept { down_ = false; }
    [[nodiscard]] bool down() const noexcept { return down_; }

private:
    bool down_ = false;
    bool on_ = false;
    int x_ = 0;
    int y_ = 0;
};

// A pattern's name for a tile too narrow for all of it: "TRESI", "HALVE".
[[nodiscard]] std::string chop_pattern_short(int pattern);

} // namespace pun::ui
