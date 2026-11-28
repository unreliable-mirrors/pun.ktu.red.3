// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The design language (ADR 0019) as constants: "terminal punk", phosphor
// green on violet-black, flat and square. 1 px borders, no rounded
// corners, shadows or gradients, no hover effects, no easing.
//
// The UI type is OCR A from the Tsukurimashou project, bundled in the exe
// (issue #91, amending 0019; notice in assets/fonts/OCRA-NOTICE.txt); if it
// cannot be loaded, OCR A Extended, else the system monospace. The logo is
// Watch MN by name (not bundled), else the system sans-serif. Resolved once,
// on first use.

#include <juce_graphics/juce_graphics.h>

#include <array>
#include <vector>

namespace pun::app::theme {

inline const juce::Colour background{0xff0a031au}; // also text on solid fills
inline const juce::Colour green{0xff00ff55u};      // default text and 1 px borders
inline const juce::Colour lavender{0xffede6ffu};   // the logo's TU.RED, slogans, secondary text
inline const juce::Colour magenta{0xffff00ffu};    // the logo's PUN.K
inline const juce::Colour master{0xffccccccu};     // output / master
inline const juce::Colour alarm{0xffff0000u};      // alarm only

// "Exists, not selected": a colour at 40% (alpha 0x66).
inline constexpr float dim_alpha = static_cast<float>(0x66) / 255.0f;
[[nodiscard]] inline juce::Colour dim(juce::Colour c) { return c.withAlpha(dim_alpha); }

// Track colours (ADR 0052); with more than 8 tracks they repeat.
inline const std::array<juce::Colour, 8> track_colours{
    juce::Colour{0xff00e5ffu}, // CYAN
    juce::Colour{0xffff8a00u}, // ORANGE
    juce::Colour{0xff4f8bffu}, // AZURE
    juce::Colour{0xffffe600u}, // YELLOW
    juce::Colour{0xffa77bffu}, // VIOLET
    juce::Colour{0xffd8b27au}, // SAND
    juce::Colour{0xff00b39bu}, // TEAL
    juce::Colour{0xffff6ec7u}, // PINK
};
[[nodiscard]] inline juce::Colour track_colour(std::size_t track) { return track_colours[track % track_colours.size()]; }

inline constexpr float border = 1.0f;

// The type family in use (the bundled OCR A, OCR A Extended or the system
// monospace)
// and the logo's (Watch MN or the system sans-serif).
[[nodiscard]] const juce::String& type_family();
[[nodiscard]] const juce::String& logo_family();

// The family font() falls back to for characters OCR A lacks (issue #150).
[[nodiscard]] const std::vector<juce::String>& fallback_type_families();

[[nodiscard]] juce::Font font(float height);
[[nodiscard]] juce::Font logo_font(float height);

// A 1 px square frame inside `bounds`.
void draw_frame(juce::Graphics& g, juce::Rectangle<int> bounds, juce::Colour colour);

// A frame of dashes (or dots) along r's four edges, in g's colour: what
// Graphics::drawDashedLine draws for each edge (clockwise from the top left,
// each starting with a dash of `on`, butt ends, `thickness` across the
// line), but filled as rectangles instead of stroked paths (issue #96: the
// MIDI learn tags' dashed boxes were a third of a full repaint).
void dashed_frame(juce::Graphics& g, juce::Rectangle<float> r, float on, float off, float thickness = 1.0f);

// A MIDI learn tag with nothing learned (+ LEARN): `box` filled dark, a
// lavender 2 / 2 dashed frame, the label centred in 10 px lavender type.
// Drawn as one cached picture (issue #150: a SCENES grid has a hundred).
void unlearned_tag(juce::Graphics& g, juce::Rectangle<int> box, const juce::String& label);

} // namespace pun::app::theme
