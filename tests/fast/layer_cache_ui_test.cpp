// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Parts drawn from their last paint (issue #204, layer_cache): without a
// window, painted through the software renderer with software layers (the
// app uses OpenGL ones; the logic is the same). A settled part is drawn from
// its picture with the same pixels, translucent paint included; its own
// repaint, or its owner's, marks the picture out of date and it paints
// directly while it changes; the frame's repaint does not; switched off, or
// with children on show, a part paints directly; Controls have layers.

#include "Controls.h"
#include "LayerCache.h"
#include "Theme.h"

#include "support/ui_clock.hpp"

#include <pun/ui/layer_cache.hpp>

#include <catch2/catch_test_macros.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

namespace layer_cache = pun::app::layer_cache;
namespace theme = pun::app::theme;

namespace {

// An opaque part that counts its paints. It paints translucently on what is
// under it, as a solo-dimmed TRACKS cell does.
class Part final : public juce::Component {
public:
    Part()
    {
        setOpaque(true);
        layer_cache::attach(*this);
    }
    void paint(juce::Graphics& g) override
    {
        ++paints;
        g.setColour(colour.withAlpha(0.4f));
        g.fillRect(getLocalBounds());
        g.setColour(colour);
        g.fillRect(4, 4, 12, 12);
        g.drawRect(getLocalBounds().reduced(1), 1);
    }
    void set_colour(juce::Colour c)
    {
        colour = c;
        repaint();
    }
    int paints = 0;
    juce::Colour colour = theme::green;
};

class Block final : public juce::Component {
public:
    void paint(juce::Graphics& g) override { g.fillAll(theme::background); }
};

// The frame: a root whose own repaints do not reach the layers.
struct Frame {
    juce::Component root;
    Block block;
    Part part;
    Frame()
    {
        root.getProperties().set(layer_cache::root_property, true);
        root.setBounds(0, 0, 240, 120);
        block.setBounds(20, 10, 200, 100);
        part.setBounds(30, 20, 80, 40);
        root.addAndMakeVisible(block);
        block.addAndMakeVisible(part);
    }
    juce::Image paint()
    {
        layer_cache::begin_paint();
        return root.createComponentSnapshot(root.getLocalBounds(), true, 1.0f, juce::SoftwareImageType());
    }
};

struct SoftwareLayers {
    SoftwareLayers()
    {
        layer_cache::use_software_images(true);
        layer_cache::set_enabled(true);
    }
    ~SoftwareLayers()
    {
        layer_cache::use_software_images(false);
        layer_cache::set_enabled(true);
    }
};

int differing_pixels(const juce::Image& a, const juce::Image& b)
{
    int n = 0;
    for (int y = 0; y < a.getHeight(); ++y) {
        for (int x = 0; x < a.getWidth(); ++x) {
            n += a.getPixelAt(x, y) != b.getPixelAt(x, y) ? 1 : 0;
        }
    }
    return n;
}

// Paints until the part draws from its picture (at most a few paints).
void settle(Frame& f)
{
    pun::test::advance_ui_clock(pun::ui::layer_cool_ms);
    for (int i = 0; i < 4 && !layer_cache::is_current(f.part); ++i) {
        (void)f.paint();
    }
    REQUIRE(layer_cache::is_current(f.part));
}

} // namespace

TEST_CASE("layer cache: a settled part is drawn from its picture with the same pixels", "[layer_cache]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    SoftwareLayers software;
    Frame f;
    pun::test::advance_ui_clock(pun::ui::layer_cool_ms); // set up long ago
    (void)f.paint();
    CHECK(f.part.paints == 1); // directly
    CHECK_FALSE(layer_cache::is_current(f.part));
    (void)f.paint();
    CHECK(f.part.paints == 2); // into its picture
    CHECK(layer_cache::is_current(f.part));
    const auto layered = f.paint();
    const auto again = f.paint();
    CHECK(f.part.paints == 2); // drawn from it
    CHECK(differing_pixels(layered, again) == 0);

    layer_cache::set_enabled(false);
    const auto direct = f.paint();
    CHECK(f.part.paints == 3);
    CHECK(differing_pixels(layered, direct) == 0); // translucent paint on the background, the same
    CHECK(direct.getPixelAt(50 + 40, 30 + 30) != theme::background);
}

TEST_CASE("layer cache: a closing context takes every picture, and the parts make them again", "[layer_cache]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    SoftwareLayers software;
    Frame f;
    settle(f);
    const auto before = f.paint();
    layer_cache::context_closing(f.root);
    CHECK_FALSE(layer_cache::is_current(f.part));
    CHECK(layer_cache::has_layer(f.part));
    settle(f);
    CHECK(differing_pixels(before, f.paint()) == 0);
}

TEST_CASE("layer cache: a part's own repaint makes it paint directly until it settles", "[layer_cache]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    SoftwareLayers software;
    Frame f;
    settle(f);
    const int before = f.part.paints;

    f.part.set_colour(theme::alarm);
    CHECK_FALSE(layer_cache::is_current(f.part));
    const auto changed = f.paint();
    CHECK(f.part.paints == before + 1);
    (void)f.paint();
    CHECK(f.part.paints == before + 2); // still changing: directly again
    CHECK_FALSE(layer_cache::is_current(f.part));

    settle(f);
    const int settled = f.part.paints;
    const auto layered = f.paint();
    CHECK(f.part.paints == settled);
    CHECK(differing_pixels(changed, layered) == 0); // the new colour in the picture
    CHECK(layered.getPixelAt(50 + 8, 30 + 8) == theme::alarm); // the part is at (50, 30) in the frame
}

TEST_CASE("layer cache: a repaint of the part's owner reaches it, the frame's does not", "[layer_cache]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    SoftwareLayers software;
    Frame f;
    settle(f);
    CHECK(layer_cache::has_layer(f.block)); // a pass-through layer above the part
    CHECK_FALSE(layer_cache::has_layer(f.root));

    f.root.repaint(); // a full repaint of the frame
    CHECK(layer_cache::is_current(f.part));
    const int before = f.part.paints;
    (void)f.paint();
    CHECK(f.part.paints == before);

    f.block.repaint(); // its owner's
    CHECK_FALSE(layer_cache::is_current(f.part));
    (void)f.paint();
    CHECK(f.part.paints == before + 1);

    settle(f);
    f.block.repaint({0, 0, 5, 5}); // elsewhere in the owner: not over the part
    CHECK(layer_cache::is_current(f.part));
}

TEST_CASE("layer cache: switched off, or with children on show, a part paints directly", "[layer_cache]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    SoftwareLayers software;
    Frame f;
    settle(f);

    layer_cache::set_enabled(false);
    int before = f.part.paints;
    (void)f.paint();
    (void)f.paint();
    CHECK(f.part.paints == before + 2);
    layer_cache::set_enabled(true);

    Block child;
    child.setBounds(2, 2, 10, 10);
    f.part.addAndMakeVisible(child);
    pun::test::advance_ui_clock(pun::ui::layer_cool_ms);
    before = f.part.paints;
    for (int i = 0; i < 4; ++i) {
        (void)f.paint();
    }
    CHECK(f.part.paints == before + 4);
    CHECK_FALSE(layer_cache::is_current(f.part));
}

TEST_CASE("layer cache: without software layers a software paint draws directly; controls have layers", "[layer_cache]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    Frame f; // software images off: the app's snapshots paint parts directly
    pun::test::advance_ui_clock(pun::ui::layer_cool_ms);
    for (int i = 0; i < 4; ++i) {
        (void)f.paint();
    }
    CHECK(f.part.paints == 4);
    CHECK_FALSE(layer_cache::is_current(f.part));

    pun::app::TapButton button("PLAY");
    CHECK(layer_cache::has_layer(button));
}
