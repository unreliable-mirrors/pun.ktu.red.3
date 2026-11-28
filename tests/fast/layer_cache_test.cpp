// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// When a part is drawn from its layer (issue #204): ui::LayerPolicy and
// ui::LayerBudget. A part that changed in the last 250 ms paints directly;
// a settled part draws its picture when it is up to date, and makes it again
// only on the second paint after it settled, so a part painted only when it
// changes never makes one; at most 6 pictures are made per paint.

#include <pun/ui/layer_cache.hpp>

#include <catch2/catch_test_macros.hpp>

using pun::ui::layer_cool_ms;
using pun::ui::layer_renders_per_paint;
using pun::ui::LayerBudget;
using pun::ui::LayerPolicy;
using pun::ui::LayerUse;

TEST_CASE("layer policy: a part that never changed makes its picture on its second paint", "[layer_cache]")
{
    LayerPolicy p;
    CHECK_FALSE(p.ever_changed());
    CHECK(p.paint(1000.0, false) == LayerUse::direct);
    CHECK(p.paint(1001.0, false) == LayerUse::make);
    CHECK(p.paint(1002.0, true) == LayerUse::draw);
    CHECK(p.paint(5000.0, true) == LayerUse::draw);
}

TEST_CASE("layer policy: a changed part paints directly until it has kept still 250 ms", "[layer_cache]")
{
    LayerPolicy p;
    (void)p.paint(0.0, false);
    (void)p.paint(1.0, false);
    REQUIRE(p.paint(2.0, true) == LayerUse::draw);

    p.changed(100.0);
    CHECK(p.ever_changed());
    CHECK(p.paint(100.0, false) == LayerUse::direct);
    CHECK(p.paint(100.0 + layer_cool_ms - 1.0, false) == LayerUse::direct);
    // Settled: the first paint after is direct, the second makes the picture.
    CHECK(p.paint(100.0 + layer_cool_ms, false) == LayerUse::direct);
    CHECK(p.paint(100.0 + layer_cool_ms + 7.0, false) == LayerUse::make);
    CHECK(p.paint(100.0 + layer_cool_ms + 14.0, true) == LayerUse::draw);
}

TEST_CASE("layer policy: a picture still up to date is not drawn while the part is changing", "[layer_cache]")
{
    LayerPolicy p;
    p.changed(0.0);
    CHECK(p.paint(10.0, true) == LayerUse::direct);
    CHECK(p.paint(layer_cool_ms, true) == LayerUse::draw);
}

TEST_CASE("layer policy: a part painted only when it changes never makes a picture", "[layer_cache]")
{
    // A counter repainted each second, and only then (the frame repainting
    // what changed): each paint finds it just changed.
    LayerPolicy p;
    for (int i = 0; i < 10; ++i) {
        const double t = 1000.0 * i;
        p.changed(t);
        CHECK(p.paint(t + 1.0, false) == LayerUse::direct);
    }
    // Repainted once more after it settled (a sibling's repaint): still
    // direct, the picture would only pay on a later paint.
    CHECK(p.paint(10000.0 + layer_cool_ms, false) == LayerUse::direct);
}

TEST_CASE("layer policy: a change between settled paints starts the count again", "[layer_cache]")
{
    LayerPolicy p;
    p.changed(0.0);
    CHECK(p.paint(layer_cool_ms, false) == LayerUse::direct); // first settled paint
    p.changed(layer_cool_ms + 1.0);
    CHECK(p.paint(2.0 * layer_cool_ms + 1.0, false) == LayerUse::direct); // first again, not the second
    CHECK(p.paint(2.0 * layer_cool_ms + 2.0, false) == LayerUse::make);
}

TEST_CASE("layer budget: six pictures per paint, again after the next paint begins", "[layer_cache]")
{
    LayerBudget b;
    b.begin_paint();
    for (int i = 0; i < layer_renders_per_paint; ++i) {
        CHECK(b.take());
    }
    CHECK_FALSE(b.take());
    CHECK(b.used() == layer_renders_per_paint);
    b.begin_paint();
    CHECK(b.used() == 0);
    CHECK(b.take());
}
