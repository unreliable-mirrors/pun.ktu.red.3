// The text image cache (issue #93): a string drawn from its cached image
// looks as drawn directly (same glyphs, sub-pixel position and colour,
// including a colour with alpha), a second draw reuses the image, and
// switched off it draws directly.

#include "TextCache.h"
#include "Theme.h"

#include <catch2/catch_test_macros.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <algorithm>
#include <cstdlib>
#include <functional>

namespace text_cache = pun::app::text_cache;
namespace theme = pun::app::theme;

namespace {

juce::Image render(const std::function<void(juce::Graphics&)>& paint)
{
    juce::Image image(juce::Image::RGB, 320, 90, true, juce::SoftwareImageType());
    juce::Graphics g(image);
    g.fillAll(theme::background);
    paint(g);
    return image;
}

// The largest difference of any channel at any pixel, and how many pixels
// differ at all.
struct Difference {
    int max = 0;
    int pixels = 0;
};

Difference compare(const juce::Image& a, const juce::Image& b)
{
    Difference d;
    for (int y = 0; y < a.getHeight(); ++y) {
        for (int x = 0; x < a.getWidth(); ++x) {
            const auto p = a.getPixelAt(x, y);
            const auto q = b.getPixelAt(x, y);
            const int m = std::max({std::abs(p.getRed() - q.getRed()), std::abs(p.getGreen() - q.getGreen()),
                                    std::abs(p.getBlue() - q.getBlue())});
            d.max = std::max(d.max, m);
            d.pixels += m > 0 ? 1 : 0;
        }
    }
    return d;
}

int lit_pixels(const juce::Image& a)
{
    int n = 0;
    for (int y = 0; y < a.getHeight(); ++y) {
        for (int x = 0; x < a.getWidth(); ++x) {
            n += a.getPixelAt(x, y) != theme::background ? 1 : 0;
        }
    }
    return n;
}

} // namespace

TEST_CASE("text cache: a string drawn from its image looks as drawn directly", "[ui][text]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    text_cache::set_enabled(true);
    text_cache::clear();

    const juce::String s = "CLIP_012 05/16 ... A LONGER LINE THAT IS CUT";
    for (const auto colour : {theme::green, theme::dim(theme::lavender), theme::track_colour(1)}) {
        for (const float x : {10.0f, 10.25f, 10.6f}) {
            INFO("colour " << colour.toDisplayString(true) << ", x " << x);
            const juce::Rectangle<float> area(x, 8.0f, 230.0f, 18.0f);
            const juce::Rectangle<int> box(12, 40, 120, 20);

            const auto direct = render([&](juce::Graphics& g) {
                g.setFont(theme::font(15.0f));
                g.setColour(colour);
                g.drawText(s, area, juce::Justification::centredLeft, true);
                g.drawFittedText(s, box, juce::Justification::centred, 1, 0.7f);
                g.setFont(theme::font(12.0f));
                juce::GlyphArrangement line;
                line.addLineOfText(theme::font(12.0f), "ROOT C3 +00 CT", 0.0f, 0.0f);
                line.draw(g, juce::AffineTransform::translation(150.0f, 80.0f));
            });
            const auto cached = render([&](juce::Graphics& g) {
                g.setFont(theme::font(15.0f));
                g.setColour(colour); // as the callers do: drawn opaque, the alpha is in the image
                text_cache::draw(g, s, area, juce::Justification::centredLeft, true, colour);
                text_cache::draw_fitted(g, s, box, juce::Justification::centred, 1, 0.7f, colour);
                text_cache::draw_line(g, "ROOT C3 +00 CT", theme::font(12.0f), {150.0f, 80.0f}, colour);
            });
            REQUIRE(lit_pixels(direct) > 200);
            const auto d = compare(direct, cached);
            CHECK(d.max <= 2); // rounding in the blend, nothing a viewer could see
        }
    }
}

TEST_CASE("text cache: a second draw reuses the image; a new colour or string makes one", "[ui][text]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    text_cache::set_enabled(true);
    text_cache::clear();
    const auto made0 = text_cache::stats().made;

    const juce::Rectangle<int> box(4, 4, 200, 20);
    auto draw = [&](const juce::String& s, juce::Colour c) {
        (void)render([&](juce::Graphics& g) {
            g.setFont(theme::font(14.0f));
            text_cache::draw(g, s, box, juce::Justification::centredLeft, false, c);
        });
    };
    draw("IDLE C3", theme::green);
    CHECK(text_cache::stats().made == made0 + 1);
    draw("IDLE C3", theme::green);
    CHECK(text_cache::stats().made == made0 + 1);
    draw("IDLE C3", theme::lavender);
    CHECK(text_cache::stats().made == made0 + 2);
    draw("IDLE D3", theme::green);
    CHECK(text_cache::stats().made == made0 + 3);
    CHECK(text_cache::stats().entries == 3);

    // g is left in the text's colour, as after setColour and drawing directly.
    const auto image = render([&](juce::Graphics& g) {
        g.setFont(theme::font(14.0f));
        text_cache::draw(g, "X", box, juce::Justification::centredLeft, false, theme::alarm);
        g.fillRect(250, 50, 4, 4);
    });
    CHECK(image.getPixelAt(251, 51) == theme::alarm);

    // Off: drawn directly, nothing cached.
    text_cache::set_enabled(false);
    draw("IDLE E3", theme::green);
    CHECK(text_cache::stats().entries == 0);
    CHECK(text_cache::stats().made == made0 + 4); // the four above, and "X"
    text_cache::set_enabled(true);
}
