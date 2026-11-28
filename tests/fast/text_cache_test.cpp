// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The text image cache (issue #93): a string drawn from its cached image
// looks as drawn directly (same glyphs, sub-pixel position and colour,
// including a colour with alpha), a second draw reuses the image, and
// switched off it draws directly. Issue #96: a string's width remembered,
// and dashed frames filled as rectangles look as drawDashedLine draws them.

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

TEST_CASE("text cache: a prepared string is made by warm(), outside the paint, and its draw makes nothing", "[ui][text]")
{
    // Issue #150: the next step's counter noted in one paint, made between
    // paints, drawn from the cache in the paint that shows it.
    juce::ScopedJuceInitialiser_GUI juce_init;
    text_cache::set_enabled(true);
    text_cache::clear();
    const juce::Rectangle<int> box(10, 30, 200, 17);
    const juce::Rectangle<float> line(10.25f, 60.0f, 220.0f, 16.0f);
    const auto colour = theme::track_colour(2);
    const auto paint = [&](const juce::String& fitted, const juce::String& plain, bool prepare) {
        return render([&](juce::Graphics& g) {
            g.setFont(theme::font(14.0f));
            if (prepare) {
                text_cache::prepare_fitted(g, fitted, box, juce::Justification::centredLeft, 1, 0.75f, colour);
                g.setFont(theme::font(11.0f));
                text_cache::prepare(g, plain, line, juce::Justification::centredLeft, false, colour);
                return;
            }
            text_cache::draw_fitted(g, fitted, box, juce::Justification::centredLeft, 1, 0.75f, colour);
            g.setFont(theme::font(11.0f));
            text_cache::draw(g, plain, line, juce::Justification::centredLeft, false, colour);
        });
    };
    const juce::String next = "CLIP_012 06/16";
    const auto plain = juce::String::fromUTF8("HAND \xc2\xb7 BAR 3/8");

    // Noted: nothing is made in the paint; twice is noted once.
    const auto s0 = text_cache::stats();
    (void)paint(next, plain, true);
    (void)paint(next, plain, true);
    CHECK(text_cache::stats().made == s0.made);
    CHECK(text_cache::stats().prepared == 2);

    // warm() makes at most what it is given, oldest first.
    CHECK(text_cache::warm(1) == 1);
    CHECK(text_cache::stats().prepared == 1);
    CHECK(text_cache::warm(8) == 1);
    CHECK(text_cache::warm(8) == 0);
    CHECK(text_cache::stats().made == s0.made + 2);
    CHECK(text_cache::stats().warmed == s0.warmed + 2);

    // The paint that shows them makes nothing, and they look as drawn
    // directly.
    const auto shown = paint(next, plain, false);
    CHECK(text_cache::stats().made == s0.made + 2);

    // A string already cached is not noted again.
    (void)paint(next, plain, true);
    CHECK(text_cache::stats().prepared == 0);

    text_cache::set_enabled(false); // (this clears the cache)
    const auto direct = paint(next, plain, false);
    text_cache::set_enabled(true);
    REQUIRE(lit_pixels(direct) > 100);
    CHECK(compare(direct, shown).max <= 2);

    // Past 128 noted, the oldest goes.
    for (int i = 0; i < 140; ++i) {
        (void)render([&](juce::Graphics& g) {
            g.setFont(theme::font(14.0f));
            text_cache::prepare(g, "BAR " + juce::String(i), line, juce::Justification::centredLeft, false, colour);
        });
    }
    CHECK(text_cache::stats().prepared == 128);
    text_cache::clear();
    CHECK(text_cache::stats().prepared == 0);
}

TEST_CASE("theme: a + LEARN tag drawn as its cached picture looks as drawn directly, anywhere", "[ui][text]")
{
    // Issue #150: the dark box, the 2 / 2 dashes half a pixel outside it
    // and the label, one image.
    juce::ScopedJuceInitialiser_GUI juce_init;
    text_cache::set_enabled(true);
    text_cache::clear();
    const auto tags = [](juce::Graphics& g) {
        g.setColour(theme::track_colour(3).withAlpha(0.3f)); // something under the tags' outer half pixel
        g.fillRect(0, 0, 320, 90);
        theme::unlearned_tag(g, {20, 20, 55, 13}, "+ LEARN");
        theme::unlearned_tag(g, {101, 47, 55, 13}, "+ LEARN"); // the same picture elsewhere
        theme::unlearned_tag(g, {200, 30, 40, 13}, "+ LEARN"); // another size: its own
    };
    const auto cached = render(tags);
    const auto again = render(tags);
    text_cache::set_enabled(false);
    const auto direct = render(tags);
    text_cache::set_enabled(true);
    REQUIRE(lit_pixels(direct) > 300);
    CHECK(compare(cached, again).pixels == 0);
    CHECK(compare(direct, cached).max <= 2);
}

TEST_CASE("theme: the characters OCR A lacks come from the same fallback faces, named once", "[ui][text]")
{
    // Issue #150: JUCE asked DirectWrite for a fallback for each new string
    // with ·, × or a mark in it (a new typeface each time, 0.1-1.4 ms); the
    // font now names the fallback families. The same glyphs either way.
    juce::ScopedJuceInitialiser_GUI juce_init;
    text_cache::set_enabled(false); // the glyphs themselves, not the cache
    const auto& families = theme::fallback_type_families();
    REQUIRE_FALSE(families.empty());
    for (const char* utf8 : {"HAND \xc2\xb7 BAR 3/8", "IN CHAIN \xc3\x97" "3", "4 BARS \xc3\x97 2", "\xe2\x96\xa0 STOP",
                             "\xe2\x96\xb6 \xe2\x97\x80 \xe2\x96\xb2 \xe2\x96\xbc \xe2\x97\x8f \xe2\x97\x86 \xe2\x96\xa1",
                             "\xe2\x9c\x93 \xe2\x96\xb8 \xe2\x96\xb7 \xe2\x88\x92 \xe2\x88\x85"}) {
        const auto s = juce::String::fromUTF8(utf8);
        for (const float size : {9.0f, 11.0f, 14.0f, 18.0f}) {
            INFO(utf8 << " at " << size);
            auto named = theme::font(size);
            auto system = named;
            system.setPreferredFallbackFamilies({});
            const auto draw = [&](const juce::Font& f) {
                return render([&](juce::Graphics& g) {
                    g.setColour(theme::green);
                    g.setFont(f);
                    g.drawText(s, juce::Rectangle<float>(6.0f, 20.0f, 300.0f, 30.0f), juce::Justification::centredLeft, false);
                });
            };
            const auto a = draw(system);
            REQUIRE(lit_pixels(a) > 20);
            CHECK(compare(a, draw(named)).pixels == 0);
        }
    }
    text_cache::set_enabled(true);
}

TEST_CASE("text cache: a string's width is remembered and equals the measured one", "[ui][text]")
{
    text_cache::set_enabled(true);
    const auto font = theme::font(10.0f);
    for (const juce::String s : {"+ LEARN", "CC 74 CH 1", "PUN.K"}) {
        const float direct = juce::GlyphArrangement::getStringWidth(font, s);
        REQUIRE(text_cache::width(font, s) == direct);
        REQUIRE(text_cache::width(font, s) == direct); // the remembered one
    }
    // Another size is another width.
    REQUIRE(text_cache::width(theme::font(20.0f), "+ LEARN") > text_cache::width(font, "+ LEARN"));
    text_cache::set_enabled(false);
    REQUIRE(text_cache::width(font, "+ LEARN") == juce::GlyphArrangement::getStringWidth(font, "+ LEARN"));
    text_cache::set_enabled(true);
}

TEST_CASE("theme: a dashed frame filled as rectangles looks as drawDashedLine draws it", "[ui][text]")
{
    // The patterns in use: learn tags (2 / 2), dotted (1.5 / 2.5, 1.5 / 3 at
    // 2 px), + ADD (4 / 3, 5 / 3), on whole and half pixels.
    struct Case {
        juce::Rectangle<float> r;
        float on, off, thickness;
    };
    for (const Case c : {Case{{10.5f, 10.5f, 51.0f, 12.0f}, 2.0f, 2.0f, 1.0f},
                         Case{{80.5f, 10.5f, 43.0f, 43.0f}, 1.5f, 2.5f, 1.0f},
                         Case{{140.0f, 10.0f, 60.0f, 40.0f}, 1.5f, 3.0f, 2.0f},
                         Case{{210.5f, 10.5f, 95.0f, 71.0f}, 4.0f, 3.0f, 1.0f},
                         Case{{20.5f, 40.5f, 47.0f, 37.0f}, 5.0f, 3.0f, 1.0f}}) {
        const auto stroked = render([&](juce::Graphics& g) {
            g.setColour(theme::lavender);
            const float dashes[] = {c.on, c.off};
            const auto& r = c.r;
            for (const auto& line : {juce::Line<float>(r.getTopLeft(), r.getTopRight()),
                                     juce::Line<float>(r.getTopRight(), r.getBottomRight()),
                                     juce::Line<float>(r.getBottomRight(), r.getBottomLeft()),
                                     juce::Line<float>(r.getBottomLeft(), r.getTopLeft())}) {
                g.drawDashedLine(line, dashes, 2, c.thickness);
            }
        });
        const auto filled = render([&](juce::Graphics& g) {
            g.setColour(theme::lavender);
            theme::dashed_frame(g, c.r, c.on, c.off, c.thickness);
        });
        const auto d = compare(stroked, filled);
        INFO("on " << c.on << " off " << c.off << " thickness " << c.thickness << ": " << d.pixels << " px, max "
                   << d.max);
        // The same dashes: at most a few levels of antialiasing apart.
        REQUIRE(lit_pixels(filled) > 0);
        REQUIRE(d.max <= 4); // measured: 1-2 levels
    }
}
