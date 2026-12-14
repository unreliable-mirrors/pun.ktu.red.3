// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// Modulation brackets on the target controls (issue #126; ADR 0064, 0147,
// 0163): the plain part, unit tested without a window. ValueControl
// (app/src/ui/Controls) draws them; the app's ModBracketsDriver walks the
// frame for the controls and sets them from the readout (about 30 Hz).
//
// - Every on-screen control whose value action maps to a target
//   (mod_target_of, 0162: the pinned track, else the selected one) shows one
//   lavender bracket per assignment that reaches that target (the readout's
//   `resolved`; inactive ones are left out), [lo, hi] along the control's
//   value axis, stacked outward from the edge in bank order. At most
//   max_shown brackets are drawn; the tag counts the rest.
// - A line at the value after modulation (the readout's `value`); the fill
//   stays the player's own value (the control's).
// - A tag names the modulators: "M3", "M3 M7", from three on "M3+2" (the
//   first and how many more; also the short form when the long one doesn't
//   fit).
// - A bracket whose modulator doesn't sound is dashed. A range clipped at an
//   end stops at the edge with a dotted stub, and the control shows MAX (top)
//   or MIN (bottom) with a triangle; not red.
// - The readout's numbers are in the target's 0..1. A control's normal is
//   its own ValueSpec's: the value goes through the target's units
//   (engine::mod_display_value) into the control's spec when their ranges
//   agree (or agree as a percent: 0..1 shown 0..100), else is used as it is.
//
// - A synced length (issue #301, ADR 0345): the ends stand on the entries
//   they reach, and a short mark (no line) on the one playing (ModulatorsView::length; the
//   readout's value is where the sum points). `length` is its index: the
//   control shows it instead of the player's value (not while dragged).
//   CHOP's RATE and PATTERN the same way (issue #338).
//
// Message thread only.

#include <pun/engine/mod_params.hpp>
#include <pun/engine/mod_readout.hpp>
#include <pun/ui/controls.hpp>
#include <pun/ui/view_model.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace pun::ui {

namespace mod_brackets {
inline constexpr std::size_t max_shown = 3;       // brackets drawn; the tag counts the rest
inline constexpr float lane = 5.0f;               // px between stacked brackets
inline constexpr float edge_vertical = 4.0f;      // the first lane from a tile's right edge
inline constexpr float edge_horizontal = 3.0f;    // and from a horizontal bar's bottom edge
inline constexpr float tick = 3.0f;               // an end's tick, inward
inline constexpr float stub = 8.0f;               // a clipped end's dotted stub
inline constexpr float quantum = 1.0f / 2048.0f;  // normals rounded to this (no repaint for less)
inline constexpr double interval_ms = 1000.0 / 30.0; // the update rate
} // namespace mod_brackets

// A control's brackets as drawn.
struct ModBrackets {
    std::vector<ModBracket> shown; // bank order, at most max_shown
    std::size_t total = 0;         // brackets on the control
    std::optional<float> value;    // the value after modulation, in the control's normal
    std::string tag;               // "M3", "M3 M7", "M3+2"
    std::string tag_short;         // "M3", "M3+1": when `tag` doesn't fit
    std::optional<int> length;     // a synced length: the index playing (issue #301)
    bool max_mark = false;         // a range clipped at the top (MAX)
    bool min_mark = false;         // at the bottom (MIN)
    [[nodiscard]] bool empty() const noexcept { return total == 0; }
    friend bool operator==(const ModBrackets&, const ModBrackets&) = default;
};

// From every bracket on a control in bank order (each tagged with its
// modulator, "M3") and the value after modulation: the first max_shown
// kept, the tags of the distinct modulators, the marks. Normals are rounded
// to mod_brackets::quantum.
[[nodiscard]] ModBrackets make_mod_brackets(std::vector<ModBracket> brackets, std::optional<float> value);
// "M3" for modulator index 2.
[[nodiscard]] std::string mod_bracket_name(std::size_t modulator);

// ---------------------------------------------------------------------------
// The target's 0..1 in a control's normal

enum class ModNormalMap : std::uint8_t {
    same,    // as it is
    units,   // through the target's units into the control's spec
    percent, // the same, the units x 100 (a 0..1 parameter shown 0..100%)
};
// How a target's 0..1 maps onto a control with `spec` (`kind` the type in
// the target's slot, the readout's): through the units when the target's
// 0 and 1 land on the control's ends.
[[nodiscard]] ModNormalMap mod_normal_map(const engine::ModAddress& address, std::uint8_t kind,
                                          const ValueSpec& spec) noexcept;
[[nodiscard]] float mod_control_normal(const engine::ModAddress& address, std::uint8_t kind, const ValueSpec& spec,
                                       ModNormalMap map, float target_normal) noexcept;
// Back: the target's 0..1 whose control normal is `control_normal` (the
// demo's bases, from what the controls show).
[[nodiscard]] float mod_target_normal(const engine::ModAddress& address, std::uint8_t kind, const ValueSpec& spec,
                                      ModNormalMap map, float control_normal) noexcept;

// A control's brackets from the view's latest readout: every active
// assignment whose resolved target is `address`, in bank order, dashed when
// its modulator doesn't sound.
[[nodiscard]] ModBrackets mod_brackets_of(const ViewModel::ModulatorsView& view, const engine::ModAddress& address,
                                          const ValueSpec& spec);

// ---------------------------------------------------------------------------
// Geometry (the control's coordinates, floats)

struct ModPointF {
    float x = 0.0f;
    float y = 0.0f;
    friend bool operator==(const ModPointF&, const ModPointF&) = default;
};
struct ModLineF {
    ModPointF a;
    ModPointF b;
    friend bool operator==(const ModLineF&, const ModLineF&) = default;
};
struct ModRectF {
    float x = 0.0f;
    float y = 0.0f;
    float w = 0.0f;
    float h = 0.0f;
    [[nodiscard]] bool empty() const noexcept { return w <= 0.0f || h <= 0.0f; }
    friend bool operator==(const ModRectF&, const ModRectF&) = default;
};

// Tile knobs and vertical sliders: the brackets along the right edge of the
// value area, bottom (0) to top (1), stacked leftward. Horizontal sliders:
// along the bar's bottom edge, left (0) to right (1), stacked upward.
enum class ModBracketAxis : std::uint8_t { vertical, horizontal };

struct ModBracketShape {
    ModLineF line;           // lo to hi
    bool dashed = false;     // its modulator doesn't sound
    ModLineF lo_end;         // a tick inward, or the dotted stub at the edge
    bool lo_stub = false;
    ModLineF hi_end;
    bool hi_stub = false;
};

struct ModBracketGeometry {
    std::array<ModBracketShape, mod_brackets::max_shown> brackets{};
    std::size_t count = 0;
    std::optional<ModLineF> value; // across the value area
    ModRectF tag;                  // empty: none
    bool tag_short = false;        // the short form
    std::optional<ModPointF> max_at; // the triangle's top-left; the word right of it
    std::optional<ModPointF> min_at;
    bool mark_words = true;          // MAX / MIN beside the triangles (not on a bar under 44 px)
};

// `area` the value area (the tile, the bar); `tag_w` / `tag_short_w` the
// tags' text widths.
[[nodiscard]] ModBracketGeometry layout_mod_brackets(const ModRectF& area, ModBracketAxis axis, const ModBrackets& b,
                                                     float tag_w, float tag_short_w) noexcept;

} // namespace pun::ui
