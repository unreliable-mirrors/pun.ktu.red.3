// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "Theme.h"

#include "PunFonts.h"
#include "TextCache.h"

#include <algorithm>

namespace pun::app::theme {

namespace {

juce::String first_installed(std::initializer_list<const char*> names, const juce::String& fallback)
{
    const juce::StringArray installed = juce::Font::findAllTypefaceNames();
    for (const char* name : names) {
        if (installed.contains(name, true)) {
            return name;
        }
    }
    return fallback;
}

// The UI type (issue #91): the bundled OCR A, loaded once from the exe's
// binary data. Held for the program's life, which also keeps it registered
// by name. Null only if the data could not be loaded.
const juce::Typeface::Ptr& bundled_type()
{
    static const juce::Typeface::Ptr typeface =
        juce::Typeface::createSystemTypefaceFor(PunFonts::OCRA_otf, static_cast<std::size_t>(PunFonts::OCRA_otfSize));
    return typeface;
}

// The non-ASCII characters the UI draws (·, ×, the arrows and marks). OCR A
// has none of them: JUCE then asks DirectWrite for a system fallback for
// each string anew and gets a new typeface every time, without a glyph
// cache (issue #150: 0.1-1.4 ms a string, the bar-line spikes).
constexpr const char* fallback_probe = "\xc2\xb7\xc3\x97\xe2\x96\xb6\xe2\x96\xa0\xe2\x97\x8f\xe2\x97\x80\xe2\x96\xbc"
                                       "\xe2\x96\xb2\xe2\x97\x86\xe2\x96\xa1\xe2\x9c\x93\xe2\x96\xb8\xe2\x96\xb7\xe2\x88\x92"
                                       "\xe2\x88\x85\xe2\x80\x94\xe2\x80\xa6";

// The families DirectWrite falls back to for those characters, found once,
// in the order first needed. Named as the font's preferred fallbacks, JUCE
// takes them from its typeface cache (the same faces, the same glyphs).
const std::vector<juce::String>& fallback_families()
{
    static const std::vector<juce::String> families = [] {
        std::vector<juce::String> names;
        const auto& typeface = bundled_type();
        if (typeface == nullptr) {
            return names;
        }
        const juce::Font base(juce::FontOptions(typeface).withHeight(14.0f));
        const auto probe = juce::String::fromUTF8(fallback_probe);
        for (auto p = probe.getCharPointer(); !p.isEmpty(); ++p) {
            const auto c = juce::String::charToString(*p);
            const auto found = base.findSuitableFontForText(c);
            if (found.getTypefacePtr() != typeface) {
                if (const auto name = found.getTypefaceName(); std::find(names.begin(), names.end(), name) == names.end()) {
                    names.push_back(name);
                }
            }
        }
        return names;
    }();
    return families;
}

} // namespace

const std::vector<juce::String>& fallback_type_families() { return fallback_families(); }

const juce::String& type_family()
{
    static const juce::String family = bundled_type() != nullptr
                                           ? bundled_type()->getName() + " (bundled)"
                                           : first_installed({"OCR A Extended"}, juce::Font::getDefaultMonospacedFontName());
    return family;
}

const juce::String& logo_family()
{
    static const juce::String family = first_installed({"Watch MN"}, juce::Font::getDefaultSansSerifFontName());
    return family;
}

juce::Font font(float height)
{
    if (const auto& typeface = bundled_type(); typeface != nullptr) {
        return juce::Font(juce::FontOptions(typeface).withHeight(height).withFallbacks(fallback_families()));
    }
    return juce::Font(juce::FontOptions(type_family(), height, juce::Font::plain));
}

juce::Font logo_font(float height)
{
    return juce::Font(juce::FontOptions(logo_family(), height, juce::Font::plain));
}

void draw_frame(juce::Graphics& g, juce::Rectangle<int> bounds, juce::Colour colour)
{
    g.setColour(colour);
    g.drawRect(bounds, 1);
}

void unlearned_tag(juce::Graphics& g, juce::Rectangle<int> box, const juce::String& label)
{
    // The dashes are centred on the box's edges: half a pixel outside it.
    text_cache::draw_picture(g, "unlearned|" + label, box.expanded(1), [&](juce::Graphics& p) {
        p.setFont(font(10.0f));
        p.setColour(background);
        p.fillRect(box);
        p.setColour(lavender);
        dashed_frame(p, box.toFloat(), 2.0f, 2.0f);
        text_cache::draw(p, label, box, juce::Justification::centred, false, lavender);
    });
}

void dashed_frame(juce::Graphics& g, juce::Rectangle<float> r, float on, float off, float thickness)
{
    if (on <= 0.0f || off < 0.0f) {
        return;
    }
    const float half = thickness * 0.5f;
    const float x0 = r.getX();
    const float y0 = r.getY();
    const float x1 = r.getRight();
    const float y1 = r.getBottom();
    const float step = on + off;
    // Each edge from its start corner, as drawDashedLine walks it.
    const float w = x1 - x0;
    const float h = y1 - y0;
    if (w >= 0.1f) {
        for (float d = 0.0f; d < w; d += step) {
            const float len = std::min(on, w - d);
            g.fillRect(juce::Rectangle<float>(x0 + d, y0 - half, len, thickness));      // top, left to right
            g.fillRect(juce::Rectangle<float>(x1 - d - len, y1 - half, len, thickness)); // bottom, right to left
        }
    }
    if (h >= 0.1f) {
        for (float d = 0.0f; d < h; d += step) {
            const float len = std::min(on, h - d);
            g.fillRect(juce::Rectangle<float>(x1 - half, y0 + d, thickness, len));      // right, downward
            g.fillRect(juce::Rectangle<float>(x0 - half, y1 - d - len, thickness, len)); // left, upward
        }
    }
}

} // namespace pun::app::theme
