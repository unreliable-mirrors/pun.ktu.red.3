#include "Theme.h"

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

} // namespace

const juce::String& type_family()
{
    static const juce::String family =
        first_installed({"OCR A Std", "OCR A Extended"}, juce::Font::getDefaultMonospacedFontName());
    return family;
}

const juce::String& logo_family()
{
    static const juce::String family = first_installed({"Watch MN"}, juce::Font::getDefaultSansSerifFontName());
    return family;
}

juce::Font font(float height)
{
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
