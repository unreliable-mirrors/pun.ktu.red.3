#include "Theme.h"

#include "PunFonts.h"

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

} // namespace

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
        return juce::Font(juce::FontOptions(typeface).withHeight(height));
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

} // namespace pun::app::theme
