// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// A free knob turns the control touched last (issue #131, ADR 0151): the
// target, relative motion per knob, clamping, values that read back late or
// rounded, a cleared target, the KNOB tag; a wave handle's 0-1.

#include <pun/ui/free_knob.hpp>
#include <pun/ui/shape_controls.hpp>

#include <pun/engine/sample.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <memory>
#include <vector>

using Catch::Approx;
using pun::ui::FreeKnob;

TEST_CASE("free knob: the control touched last is the target until another is touched or it goes away",
          "[ui][free_knob]")
{
    FreeKnob knob;
    CHECK_FALSE(knob.has_target());
    knob.touch("shape_cutoff");
    CHECK(knob.target() == "shape_cutoff");
    knob.touch("trackfx_fx1_drive");
    CHECK(knob.target() == "trackfx_fx1_drive");
    knob.clear();
    CHECK_FALSE(knob.has_target());
    CHECK_FALSE(knob.tag_shown(0.0, true)); // no target, no tag
}

TEST_CASE("free knob: the first message only sets where a knob is; later ones move by (new - old) / 127",
          "[ui][free_knob]")
{
    FreeKnob knob;
    // Positions are kept with no target too.
    CHECK_FALSE(knob.turn(1, 20, 64));
    knob.touch("shape_cutoff");
    REQUIRE(knob.turn(1, 20, 74));
    CHECK(*knob.turn(1, 20, 84) == Approx(10.0f / 127.0f));
    CHECK(*knob.turn(1, 20, 80) == Approx(-4.0f / 127.0f));
    CHECK_FALSE(knob.turn(1, 20, 80)); // no motion
    // Each knob (channel, number) has its own position.
    CHECK_FALSE(knob.turn(2, 20, 0));
    CHECK_FALSE(knob.turn(1, 21, 127));
    CHECK(*knob.turn(2, 20, 127) == Approx(1.0f));
    // Out of range: ignored.
    CHECK_FALSE(knob.turn(0, 20, 10));
    CHECK_FALSE(knob.turn(17, 20, 10));
    CHECK_FALSE(knob.turn(1, 128, 10));
    CHECK(FreeKnob::cc_value(0.5f) == 64);
    CHECK(FreeKnob::cc_value(2.0f) == 127);
}

TEST_CASE("free knob: relative moves clamp at the ends and turning back frees them", "[ui][free_knob]")
{
    FreeKnob knob;
    knob.touch("master_level");
    CHECK(knob.moved(0.95f, 0.1f) == 1.0f);
    CHECK(knob.moved(0.05f, -0.1f) == 0.0f);
    CHECK(knob.moved(0.5f, 0.1f) == Approx(0.6f));
    // At the end, a knob pushing further stays; turning back moves at once.
    knob.wrote(1.0f, 1.0f, 0.0);
    CHECK(knob.moved(1.0f, 0.2f) == 1.0f);
    knob.wrote(1.0f, 1.0f, 0.0);
    CHECK(knob.moved(1.0f, -0.1f) == Approx(0.9f));
}

TEST_CASE("free knob: a value that reads back late or rounded still adds up; a change elsewhere is followed",
          "[ui][free_knob]")
{
    FreeKnob knob;
    knob.touch("trackfx_fx1_bits");
    // A stepped control: 0.5 reads back as 0.5 until a step is passed.
    float set = knob.moved(0.5f, 1.0f / 127.0f);
    knob.wrote(set, 0.5f, 0.0);
    set = knob.moved(0.5f, 1.0f / 127.0f);
    CHECK(set == Approx(0.5f + 2.0f / 127.0f));
    knob.wrote(set, 0.5f, 0.0);
    // The status lands (the step passed): from there.
    CHECK(knob.moved(0.52f, 1.0f / 127.0f) == Approx(0.52f + 1.0f / 127.0f));
    // A drag or a learned CC moved it meanwhile: from where it is now.
    knob.wrote(0.6f, 0.6f, 0.0);
    CHECK(knob.moved(0.2f, 0.1f) == Approx(0.3f));
    // Touching starts over from what the control reads.
    knob.wrote(0.9f, 0.4f, 0.0);
    knob.touch("trackfx_fx1_bits");
    CHECK(knob.moved(0.4f, 0.1f) == Approx(0.5f));
}

TEST_CASE("free knob: the KNOB tag shows for a few seconds after a turn, or while dragged", "[ui][free_knob]")
{
    FreeKnob knob;
    knob.touch("shape_attack");
    CHECK_FALSE(knob.tag_shown(1000.0, false)); // touched, not turned
    CHECK(knob.tag_shown(1000.0, true));         // dragged
    knob.wrote(0.5f, 0.5f, 1000.0);
    CHECK(knob.tag_shown(1000.0, false));
    CHECK(knob.tag_shown(1000.0 + pun::ui::free_knob_tag_ms - 1.0, false));
    CHECK_FALSE(knob.tag_shown(1000.0 + pun::ui::free_knob_tag_ms, false));
    knob.clear();
    CHECK_FALSE(knob.tag_shown(1000.0, true));
}

TEST_CASE("free knob: a wave handle reads 0-1 across the whole sound, as set_shape_handle sets it",
          "[ui][free_knob][shape]")
{
    using pun::engine::SoundSlot;
    using pun::ui::Handle;
    pun::engine::SamplerZone zone;
    CHECK_FALSE(pun::ui::shape_handle_normal(zone, Handle::start, SoundSlot::a)); // no sound
    const auto sample = pun::engine::Sample::make_mono(48000.0, std::vector<float>(48000, 0.25f));
    zone.sample = sample;
    zone.source = sample;
    const auto start = pun::ui::shape_handle_normal(zone, Handle::start, SoundSlot::a);
    REQUIRE(start);
    CHECK(*start == Approx(0.0f));
    CHECK(*pun::ui::shape_handle_normal(zone, Handle::end, SoundSlot::a) == Approx(1.0f));
    const auto moved = pun::ui::set_shape_handle(zone, Handle::start, SoundSlot::a, 0.25f);
    CHECK(*pun::ui::shape_handle_normal(moved, Handle::start, SoundSlot::a) == Approx(0.25f).margin(0.01));
    CHECK_FALSE(pun::ui::shape_handle_normal(zone, Handle::attack, SoundSlot::a)); // a knob's
    CHECK_FALSE(pun::ui::shape_handle_normal(zone, Handle::start, SoundSlot::b));  // no B
}
