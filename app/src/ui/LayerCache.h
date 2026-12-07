// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once
// Parts drawn from their last paint (issue #204).
//
// A full repaint of the frame painted every part again: each string a
// textured quad with its own draw call and shader switch, each tile a few
// rectangles, 200-290 strings at 1920. Most parts look the same from one
// paint to the next. A part with a layer keeps its last paint as an OpenGL
// image (painted by the same OpenGL renderer, on the background, so the same
// pixels) and draws that image, one quad, while it stays the same:
//
// - attach(c) gives c a layer (juce::CachedComponentImage); every Control
//   has one. Only an opaque part with no children on show, painted by the
//   OpenGL renderer, is drawn from its picture; otherwise it paints as
//   before (snapshots, --no-opengl, containers such as SHAPE's wave).
// - A repaint() of the part, or of any component above it inside its block
//   (its owner's own repaint, a sibling moving over it), marks the picture
//   out of date, wherever that would have repainted the part before: the
//   components above a layered part get a pass-through layer that hands
//   their repaints down. The frame's own repaint does not: a full repaint of
//   the frame draws the pictures.
// - ui::LayerPolicy: a part that changed in the last 250 ms paints directly;
//   an out-of-date picture is made again on the second paint after the part
//   settled (so a part painted only when it changes, as when the frame
//   repaints what changed, never makes one); ui::LayerBudget: at most 6
//   pictures made per paint.
//
// Message thread / the painting thread under the message manager's lock.

#include <juce_gui_basics/juce_gui_basics.h>

#include <cstdint>

namespace pun::app::layer_cache {

// Gives `c` a layer (replacing any cached image it had).
void attach(juce::Component& c);

// A new paint starts (the frame calls it before painting): the budget of
// pictures made per paint starts again.
void begin_paint();

// The OpenGL context is about to close (openGLContextClosing, on the message
// thread, the context current): lets go of every picture under `root` and of
// those waiting for the next paint. A picture must not outlive its context:
// JUCE's framebuffers call into it when they are deleted (issue #314). The
// parts make their pictures again if a context comes back.
void context_closing(juce::Component& root);

// On by default; off paints every part directly (--no-layer-cache, for
// comparison).
void set_enabled(bool on);
[[nodiscard]] bool enabled();

// For diagnostics and tests: pictures made, parts drawn from their picture,
// parts painted directly (by a layer) since start.
struct Stats {
    std::uint64_t made = 0;
    std::uint64_t drawn = 0;
    std::uint64_t direct = 0;
    double make_ms = 0.0;
};
[[nodiscard]] Stats stats();

// The property that marks the component whose own repaints do not reach the
// layers under it (the frame: a full repaint draws the pictures).
inline constexpr const char* root_property = "layer_cache_root";

// For tests: layers as software images when painted by the software renderer
// (otherwise only the OpenGL renderer's paints use them).
void use_software_images(bool on);
// For tests: whether c's picture is up to date; whether c has a layer (a
// part's, or a pass-through one above a part).
[[nodiscard]] bool is_current(const juce::Component& c);
[[nodiscard]] bool has_layer(const juce::Component& c);

} // namespace pun::app::layer_cache
