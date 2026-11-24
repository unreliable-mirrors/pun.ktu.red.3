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

// GlyphArrangement::getStringWidth(font, s), remembered (issue #96: the
// learn tags measured their labels in every paint).
[[nodiscard]] float width(const juce::Font& font, const juce::String& s);

// For tests and diagnostics: entries held, images made since start.
struct Stats {
    std::size_t entries = 0;
    std::uint64_t made = 0;
    std::uint64_t drawn = 0;
};
[[nodiscard]] Stats stats();
void clear();

// On by default; off draws every string directly, as before (--no-text-cache,
// for comparison).
void set_enabled(bool on);
[[nodiscard]] bool enabled();

} // namespace pun::app::text_cache
