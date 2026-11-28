// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once
// Text drawn as cached images (issue #93).
//
// With the OpenGL renderer, every glyph of every string is drawn from JUCE's
// glyph cache, which keeps only 128 (font, glyph) outlines; a full frame uses
// more, so each paint fetched the outlines again from the font (HarfBuzz),
// built their edge tables and filled them span by span: most of a full
// repaint's cost. Here each string is laid out the way Graphics::drawText /
// drawFittedText lay it out, rendered once (software renderer) into an ARGB
// image in its colour, and then drawn as one image: with OpenGL a single
// textured quad. Same glyphs, same sub-pixel position, same colour, so the
// look does not change.
//
// The cache is keyed on (text, font, box size, justification, fitting,
// colour, sub-pixel offset); an entry not drawn for a while is dropped when
// the cache grows. Painting happens one paint at a time (the message
// manager's lock), but a mutex keeps it safe anyway.
//
// On a display scale other than 1 or 2 (125%, 150%), where an image would be
// resampled, the text is drawn directly as before.

#include <juce_graphics/juce_graphics.h>

#include <functional>

namespace pun::app::text_cache {

// Graphics::drawText with g's current font, in `colour`; g is left in
// `colour`, as after g.setColour(colour) and drawing directly.
void draw(juce::Graphics& g, const juce::String& s, juce::Rectangle<float> area, juce::Justification just,
          bool use_ellipses, juce::Colour colour);
void draw(juce::Graphics& g, const juce::String& s, juce::Rectangle<int> area, juce::Justification just,
          bool use_ellipses, juce::Colour colour);

// Graphics::drawFittedText with g's current font, in `colour`.
void draw_fitted(juce::Graphics& g, const juce::String& s, juce::Rectangle<int> area, juce::Justification just,
                 int max_lines, float min_horizontal_scale, juce::Colour colour);

// One line of `font` with its baseline's left end at `baseline` (as
// GlyphArrangement::addLineOfText at x = 0, drawn translated there).
void draw_line(juce::Graphics& g, const juce::String& s, const juce::Font& font, juce::Point<float> baseline,
               juce::Colour colour);

// Pre-warming (issue #150). A new string costs 0.05-0.2 ms to lay out and
// render, and a bar line changes several at once (counters, positions):
// the paint that first draws them went over budget. A caller that knows a
// string's next value (the next step, the next bar) notes it with
// prepare(), as draw() would draw it now (g's font, the area, the colour);
// warm(), called outside the paint (the frame's tick), makes up to
// `max_count` noted images, oldest first. A string already cached or noted
// is not noted again; past 128 noted, the oldest goes.
void prepare(juce::Graphics& g, const juce::String& s, juce::Rectangle<float> area, juce::Justification just,
             bool use_ellipses, juce::Colour colour);
void prepare(juce::Graphics& g, const juce::String& s, juce::Rectangle<int> area, juce::Justification just,
             bool use_ellipses, juce::Colour colour);
void prepare_fitted(juce::Graphics& g, const juce::String& s, juce::Rectangle<int> area, juce::Justification just,
                    int max_lines, float min_horizontal_scale, juce::Colour colour);
int warm(int max_count);

// A small picture that looks the same wherever it is drawn (whole pixels):
// `paint` draws it in g's coordinates inside `area` (an ARGB image, once per
// name, size and display scale), then it is drawn as that image (issue
// #150: the + LEARN tags' dashed boxes, ~34 rectangles each, in every
// paint). Switched off, or at another display scale, `paint` draws in g.
void draw_picture(juce::Graphics& g, const juce::String& name, juce::Rectangle<int> area,
                  const std::function<void(juce::Graphics&)>& paint);

// GlyphArrangement::getStringWidth(font, s), remembered (issue #96: the
// learn tags measured their labels in every paint).
[[nodiscard]] float width(const juce::Font& font, const juce::String& s);

// For tests and diagnostics: entries held, images made since start (warmed
// ones included), the time spent making them, how many warm() made and how
// many wait.
struct Stats {
    std::size_t entries = 0;
    std::uint64_t made = 0;
    std::uint64_t drawn = 0;
    double make_ms = 0.0;
    std::uint64_t warmed = 0;
    std::size_t prepared = 0;
};
[[nodiscard]] Stats stats();
void clear();

// On by default; off draws every string directly, as before (--no-text-cache,
// for comparison).
void set_enabled(bool on);
[[nodiscard]] bool enabled();

} // namespace pun::app::text_cache
