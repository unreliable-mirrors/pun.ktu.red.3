// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// When a part of the frame is drawn from its last paint (issue #204).
//
// A part can keep its last paint as a picture (a layer) and draw that picture
// instead of painting again. A layer pays when the part is painted again
// while it stays the same (the frame repainted around it, a full repaint);
// making it costs a little more than painting directly, so a part that
// changes whenever it is painted (a meter, a moving playhead, a counter: the
// usual case when only what changed is repainted) would only pay. So:
//
// - LayerPolicy: a part that changed in the last layer_cool_ms paints
//   directly. Once it has kept still that long, its picture, when up to
//   date, is drawn; when out of date it is made again only on the
//   layer_paints_before_make-th paint since the part settled (painted again
//   unchanged), so a part painted only when it changes never makes one.
// - LayerBudget: at most layer_renders_per_paint pictures are made in one
//   paint (a page change settles many parts at once); the others paint
//   directly and are made in a later paint.
//
// JUCE-free; one thread (the painting one, under the message manager's lock).

#include <cstdint>

namespace pun::ui {

inline constexpr double layer_cool_ms = 250.0;
inline constexpr int layer_paints_before_make = 2;
inline constexpr int layer_renders_per_paint = 6;

enum class LayerUse : std::uint8_t {
    direct, // paint the part directly
    draw,   // draw its picture (up to date)
    make,   // make its picture again (if the budget allows), then draw it
};

class LayerPolicy {
public:
    // The part asked to be repainted (its look changed) at now_ms.
    void changed(double now_ms) noexcept;
    // The part is painted at now_ms; `current`: its picture is up to date.
    [[nodiscard]] LayerUse paint(double now_ms, bool current) noexcept;
    [[nodiscard]] bool ever_changed() const noexcept { return changed_; }

private:
    double last_change_ms_ = 0.0;
    bool changed_ = false;
    int settled_paints_ = 0; // paints since it settled
};

class LayerBudget {
public:
    // A new paint starts.
    void begin_paint() noexcept { used_ = 0; }
    // One picture may be made now (and counts); false: none left this paint.
    [[nodiscard]] bool take() noexcept;
    [[nodiscard]] int used() const noexcept { return used_; }

private:
    int used_ = 0;
};

} // namespace pun::ui
