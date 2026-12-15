// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The mapping layer (issue #6, ADR 0005, 0020): control ids, bindings as
// data, the default mapping, held notes, octave shift and range, and the
// mapper driving an engine offline. Engine only (no JUCE).

#include "support/offline_render.hpp"
#include "support/signal_analysis.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/control_event.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/input_mapping.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <span>
#include <string>
#include <vector>

using pun::engine::Action;
using pun::engine::ActionType;
using pun::engine::Binding;
using pun::engine::Command;
using pun::engine::CommandType;
using pun::engine::ControlEvent;
using pun::engine::ControlEventType;
using pun::engine::ControlId;
using pun::engine::Engine;
using pun::engine::InputMapper;
using pun::engine::Mapping;

namespace {

ControlEvent from(ControlEvent e, std::uint32_t source, std::uint32_t device = 0)
{
    e.source = source;
    e.device = device;
    return e;
}

std::vector<Command> handle(InputMapper& mapper, const ControlEvent& e)
{
    std::vector<Command> out;
    mapper.handle(e, out);
    return out;
}

bool is_note_on(const Command& c, int note)
{
    return c.type == CommandType::note_on && c.payload.note_on.note == note && c.sample_offset == 0;
}

bool is_note_off(const Command& c, int note)
{
    return c.type == CommandType::note_off && c.payload.note_off.note == note && c.sample_offset == 0;
}

constexpr float key_velocity = 100.0f / 127.0f;

} // namespace

TEST_CASE("control ids are short fixed strings; too long is empty", "[input][mapping]")
{
    const ControlId a("midi:ch16:note:127");
    CHECK(a.view() == "midi:ch16:note:127");
    CHECK(a == ControlId("midi:ch16:note:127"));
    CHECK_FALSE(a == ControlId("midi:ch16:note:12"));
    CHECK(ControlId(std::string(31, 'x')).view().size() == 31);
    CHECK(ControlId(std::string(32, 'x')).empty());
    CHECK(ControlId().empty());
}

TEST_CASE("control patterns match whole segments", "[input][mapping]")
{
    using pun::engine::control_matches;
    CHECK(control_matches("key:A", "key:A"));
    CHECK_FALSE(control_matches("key:A", "key:AB"));
    CHECK(control_matches("midi:*:note:*", "midi:ch1:note:60"));
    CHECK(control_matches("midi:*:note:*", "midi:ch16:note:0"));
    CHECK_FALSE(control_matches("midi:*:note:*", "midi:ch1:cc:7"));
    CHECK_FALSE(control_matches("midi:*:note:*", "midi:ch1:note"));
    CHECK_FALSE(control_matches("midi:*:note:*", "midi:ch1:note:60:x"));
    CHECK(control_matches("midi:*:pitch", "midi:ch3:pitch"));
    CHECK_FALSE(control_matches("key:*", ""));

    CHECK(pun::engine::last_number("midi:ch1:note:60") == 60);
    CHECK(pun::engine::last_number("key:7") == 7);
    CHECK_FALSE(pun::engine::last_number("key:A").has_value());
    CHECK_FALSE(pun::engine::last_number("midi:ch1:note:").has_value());
}

TEST_CASE("the default mapping plays A W S E D F T G Y H U J as one octave from C4", "[input][mapping]")
{
    InputMapper mapper;
    const std::string keys = "AWSEDFTGYHUJ";
    for (std::size_t i = 0; i < keys.size(); ++i) {
        const std::string control = std::string("key:") + keys[i];
        INFO(control);
        const auto on = handle(mapper, ControlEvent::press(control, 1.0f));
        REQUIRE(on.size() == 1);
        CHECK(is_note_on(on[0], 60 + static_cast<int>(i)));
        CHECK(on[0].payload.note_on.velocity == Catch::Approx(key_velocity)); // fixed, from the mapping data
        const auto off = handle(mapper, ControlEvent::release(control));
        REQUIRE(off.size() == 1);
        CHECK(is_note_off(off[0], 60 + static_cast<int>(i)));
    }
    CHECK(mapper.held_count() == 0);
}

TEST_CASE("unbound controls and number keys emit nothing", "[input][mapping]")
{
    InputMapper mapper;
    CHECK(handle(mapper, ControlEvent::press("key:Q", 1.0f)).empty());
    CHECK(handle(mapper, ControlEvent::release("key:Q")).empty());
    CHECK(handle(mapper, ControlEvent::press("gamepad:A", 1.0f)).empty());
    CHECK(handle(mapper, ControlEvent::press("", 1.0f)).empty());
    for (char digit = '0'; digit <= '9'; ++digit) {
        CHECK(handle(mapper, ControlEvent::press(std::string("key:") + digit, 1.0f)).empty());
    }
    // ADR 0406: Shift+1-8 launch scenes 1-8; the plain number keys are the
    // frame's (tracks), and 9 and 0 are bound to nothing.
    for (int n = 1; n <= 8; ++n) {
        const auto* b = mapper.find("key:Shift+" + std::to_string(n));
        REQUIRE(b != nullptr);
        CHECK(b->action.type == ActionType::launch_scene);
        CHECK(b->action.scene == n);
    }
    for (const char* none : {"key:1", "key:8", "key:9", "key:0", "key:Shift+9", "key:Shift+0"}) {
        INFO(none);
        CHECK(mapper.find(none) == nullptr);
    }
    CHECK(mapper.held_count() == 0);
}

TEST_CASE("a scene binding reports the app action scene_launch_<n>, press and release (issue #88)", "[input][mapping]")
{
    InputMapper mapper;
    std::vector<pun::engine::Command> out;
    std::vector<pun::engine::AppAction> app;
    mapper.handle(ControlEvent::press("key:Shift+8", 1.0f), out, &app);
    CHECK(out.empty());
    REQUIRE(app.size() == 1);
    CHECK(app[0].name == "scene_launch_8");
    CHECK(app[0].pressed);
    mapper.handle(ControlEvent::release("key:Shift+8"), out, &app);
    REQUIRE(app.size() == 2);
    CHECK(app[1].name == "scene_launch_8");
    CHECK_FALSE(app[1].pressed);
    mapper.handle(ControlEvent::press("key:9", 1.0f), out, &app);
    mapper.handle(ControlEvent::press("key:0", 1.0f), out, &app);
    CHECK(app.size() == 2); // 9 and 0 launch nothing (ADR 0406)
    CHECK(out.empty());
}

TEST_CASE("a mapping saved with the old number-key scenes gets the Shift+1-8 scene keys (issue #375)",
          "[input][mapping]")
{
    using pun::engine::Mapping;
    // As saved before: key:1 .. key:9, key:0 among the defaults, and a learned
    // note -> scene 3 (not one of the old defaults: kept).
    Mapping old;
    old.name = "Mine";
    old.bindings.push_back({"key:Up", pun::engine::octave_action(1)});
    for (int scene = 1; scene <= 10; ++scene) {
        old.bindings.push_back({"key:" + std::to_string(scene % 10), pun::engine::scene_action(scene)});
    }
    old.bindings.push_back({"key:Escape", pun::engine::panic_action(false, 2)});
    const Binding learned{"midi:ch1:note:36", pun::engine::scene_action(3)};
    old.bindings.push_back(learned);

    const Mapping now = pun::engine::upgrade_mapping(old);
    CHECK(now.name == "Mine");
    REQUIRE(now.bindings.size() == 1 + 8 + 1 + 1);
    CHECK(now.bindings[0].control == "key:Up");
    for (int n = 1; n <= 8; ++n) {
        CHECK(now.bindings[static_cast<std::size_t>(n)].control == "key:Shift+" + std::to_string(n));
        CHECK(now.bindings[static_cast<std::size_t>(n)].action.scene == n);
    }
    CHECK(now.bindings[9].control == "key:Escape");
    CHECK(now.bindings[10] == learned);
    // An upgraded mapping and the default one are left as they are.
    CHECK(pun::engine::upgrade_mapping(now).bindings == now.bindings);
    CHECK(pun::engine::upgrade_mapping(pun::engine::default_mapping()).bindings ==
          pun::engine::default_mapping().bindings);
}

TEST_CASE("octave keys shift later notes, clamp to the range, and held notes release correctly",
          "[input][mapping]")
{
    InputMapper mapper;
    REQUIRE(handle(mapper, ControlEvent::press("key:Up", 1.0f)).empty());
    CHECK(mapper.octave() == 1);
    (void)handle(mapper, ControlEvent::release("key:Up"));
    CHECK(mapper.octave() == 1); // only the press shifts

    auto on = handle(mapper, ControlEvent::press("key:A", 1.0f));
    REQUIRE(on.size() == 1);
    CHECK(is_note_on(on[0], 72));

    // Shift while A is held: A's release still ends 72, new presses use 48.
    (void)handle(mapper, ControlEvent::press("key:Down", 1.0f));
    (void)handle(mapper, ControlEvent::press("key:Down", 1.0f));
    CHECK(mapper.octave() == -1);
    auto off = handle(mapper, ControlEvent::release("key:A"));
    REQUIRE(off.size() == 1);
    CHECK(is_note_off(off[0], 72));
    on = handle(mapper, ControlEvent::press("key:A", 1.0f));
    REQUIRE(on.size() == 1);
    CHECK(is_note_on(on[0], 48));
    (void)handle(mapper, ControlEvent::release("key:A"));

    for (int i = 0; i < 20; ++i) {
        (void)handle(mapper, ControlEvent::press("key:Up", 1.0f));
    }
    CHECK(mapper.octave() == 4);
    on = handle(mapper, ControlEvent::press("key:J", 1.0f));
    REQUIRE(on.size() == 1);
    CHECK(is_note_on(on[0], 71 + 48));
    for (int i = 0; i < 20; ++i) {
        (void)handle(mapper, ControlEvent::press("key:Down", 1.0f));
    }
    CHECK(mapper.octave() == -4);
    on = handle(mapper, ControlEvent::press("key:A", 1.0f));
    REQUIRE(on.size() == 1);
    CHECK(is_note_on(on[0], 60 - 48));

    SECTION("a note shifted outside 0..127 plays nothing")
    {
        Mapping m;
        m.octave_min = -10;
        m.octave_max = 10;
        m.bindings = {{"key:A", pun::engine::play_note_action(120, 100, true)},
                      {"key:Up", pun::engine::octave_action(1)}};
        InputMapper wide(m);
        (void)handle(wide, ControlEvent::press("key:Up", 1.0f));
        CHECK(handle(wide, ControlEvent::press("key:A", 1.0f)).empty());
        CHECK(handle(wide, ControlEvent::release("key:A")).empty());
        CHECK(wide.held_count() == 0);
    }
}

TEST_CASE("MIDI notes, CCs, pitch and pressure pass through the default mapping", "[input][mapping]")
{
    InputMapper mapper;
    auto on = handle(mapper, from(ControlEvent::press("midi:ch1:note:64", 0.5f), 2, 7));
    REQUIRE(on.size() == 1);
    CHECK(is_note_on(on[0], 64));
    CHECK(on[0].payload.note_on.velocity == 0.5f); // the device's velocity
    auto off = handle(mapper, from(ControlEvent::release("midi:ch1:note:64"), 2, 7));
    REQUIRE(off.size() == 1);
    CHECK(is_note_off(off[0], 64));

    // MIDI notes don't follow the computer keyboard's octave.
    (void)handle(mapper, ControlEvent::press("key:Up", 1.0f));
    on = handle(mapper, from(ControlEvent::press("midi:ch10:note:36", 1.0f), 2, 7));
    REQUIRE(on.size() == 1);
    CHECK(is_note_on(on[0], 36));

    auto cc = handle(mapper, from(ControlEvent::axis("midi:ch1:cc:7", 0.25f), 2, 7));
    REQUIRE(cc.size() == 1);
    CHECK(cc[0].type == CommandType::set_parameter);
    CHECK(cc[0].payload.set_parameter.parameter == pun::engine::midi_cc_parameter_base + 7);
    CHECK(cc[0].payload.set_parameter.value == 0.25f);

    auto pitch = handle(mapper, from(ControlEvent::pitch("midi:ch1:pitch", -0.5f), 2, 7));
    REQUIRE(pitch.size() == 1);
    CHECK(pitch[0].payload.set_parameter.parameter == pun::engine::midi_pitch_parameter);
    CHECK(pitch[0].payload.set_parameter.value == -0.5f);

    auto pressure = handle(mapper, from(ControlEvent::aftertouch("midi:ch1:pressure", 0.75f), 2, 7));
    REQUIRE(pressure.size() == 1);
    CHECK(pressure[0].payload.set_parameter.parameter == pun::engine::midi_pressure_parameter);

    // Poly aftertouch on a note control: nothing in the engine takes it yet.
    CHECK(handle(mapper, from(ControlEvent::aftertouch("midi:ch10:note:36", 0.5f), 2, 7)).empty());
}

TEST_CASE("held notes are tracked per source, device and control", "[input][mapping]")
{
    InputMapper mapper;
    // Two devices hold note 60; the note off goes out with the last release.
    auto a = handle(mapper, from(ControlEvent::press("midi:ch1:note:60", 1.0f), 2, 1));
    auto b = handle(mapper, from(ControlEvent::press("midi:ch1:note:60", 1.0f), 2, 2));
    auto k = handle(mapper, from(ControlEvent::press("key:A", 1.0f), 1)); // C4 = 60 as well
    CHECK(a.size() == 1);
    CHECK(b.size() == 1);
    CHECK(k.size() == 1);
    CHECK(mapper.held_count() == 3);

    // A release from a device that never pressed does nothing.
    CHECK(handle(mapper, from(ControlEvent::release("midi:ch1:note:60"), 2, 3)).empty());

    std::vector<Command> out;
    mapper.release_device(2, 1, out);
    CHECK(out.empty()); // 60 is still held by device 2 and the keyboard
    mapper.release_source(2, out);
    CHECK(out.empty());
    auto last = handle(mapper, from(ControlEvent::release("key:A"), 1));
    REQUIRE(last.size() == 1);
    CHECK(is_note_off(last[0], 60));

    SECTION("a repeated press retriggers without a second holder")
    {
        auto again = handle(mapper, from(ControlEvent::press("midi:ch1:note:62", 0.5f), 2, 1));
        auto twice = handle(mapper, from(ControlEvent::press("midi:ch1:note:62", 0.7f), 2, 1));
        REQUIRE(twice.size() == 1);
        CHECK(is_note_on(twice[0], 62));
        CHECK(mapper.held_count() == 1);
        auto off = handle(mapper, from(ControlEvent::release("midi:ch1:note:62"), 2, 1));
        REQUIRE(off.size() == 1);
        CHECK(is_note_off(off[0], 62));
    }

    SECTION("release_all ends everything once")
    {
        (void)handle(mapper, from(ControlEvent::press("midi:ch1:note:40", 1.0f), 2, 1));
        (void)handle(mapper, from(ControlEvent::press("midi:ch1:note:41", 1.0f), 2, 1));
        (void)handle(mapper, from(ControlEvent::press("key:S", 1.0f), 1));
        out.clear();
        mapper.release_all(out);
        CHECK(out.size() == 3);
        CHECK(mapper.held_count() == 0);
        out.clear();
        mapper.release_all(out);
        CHECK(out.empty());
    }
}

TEST_CASE("app actions report press and release edges and send no command (issue #79)", "[input][mapping]")
{
    Mapping m = pun::engine::default_mapping();
    m.bindings.insert(m.bindings.begin(), {"midi:ch1:cc:21", pun::engine::app_action("play")});
    m.bindings.insert(m.bindings.begin(), {"midi:ch1:note:36", pun::engine::app_action("tap")});
    InputMapper mapper(m);
    std::vector<Command> out;
    std::vector<pun::engine::AppAction> app;

    // A learned note: press and release, no note played.
    mapper.handle(from(ControlEvent::press("midi:ch1:note:36", 1.0f, 2.0), 2), out, &app);
    CHECK(out.empty());
    REQUIRE(app.size() == 1);
    CHECK(app[0].name == "tap");
    CHECK(app[0].pressed);
    CHECK(app[0].time == 2.0);
    mapper.handle(from(ControlEvent::release("midi:ch1:note:36"), 2), out, &app);
    CHECK(out.empty());
    REQUIRE(app.size() == 2);
    CHECK(app[1].name == "tap");
    CHECK_FALSE(app[1].pressed);
    // Other notes still play.
    mapper.handle(from(ControlEvent::press("midi:ch1:note:37", 1.0f), 2), out, &app);
    CHECK(out.size() == 1);
    CHECK(app.size() == 2);

    // A CC: rising past half is a press (once), falling below is the release.
    app.clear();
    out.clear();
    for (float v : {0.2f, 0.6f, 0.8f, 1.0f, 0.4f, 0.0f, 0.9f}) {
        mapper.handle(from(ControlEvent::axis("midi:ch1:cc:21", v), 2), out, &app);
    }
    CHECK(out.empty()); // the learned CC no longer sets its parameter
    REQUIRE(app.size() == 3);
    CHECK((app[0].pressed && !app[1].pressed && app[2].pressed));
    CHECK(app[0].name == "play");

    // Without an app list the mapper still tracks edges, quietly.
    mapper.handle(from(ControlEvent::axis("midi:ch1:cc:21", 0.0f), 2), out);
    app.clear();
    mapper.handle(from(ControlEvent::axis("midi:ch1:cc:21", 1.0f), 2), out, &app);
    CHECK(app.size() == 1);
}

TEST_CASE("app value actions report every move of a CC with its value (issue #83)", "[input][mapping]")
{
    Mapping m = pun::engine::default_mapping();
    m.bindings.insert(m.bindings.begin(), {"midi:ch1:cc:74", pun::engine::app_value_action("shape_cutoff")});
    InputMapper mapper(m);
    std::vector<Command> out;
    std::vector<pun::engine::AppAction> app;
    for (float v : {0.0f, 0.25f, 0.6f, 1.0f, 0.1f}) {
        mapper.handle(from(ControlEvent::axis("midi:ch1:cc:74", v, 3.0), 2), out, &app);
    }
    CHECK(out.empty()); // no set_parameter: the app sets its knob
    REQUIRE(app.size() == 5);
    for (std::size_t i = 0; i < app.size(); ++i) {
        CHECK(app[i].name == "shape_cutoff");
        CHECK(app[i].continuous);
        CHECK(app[i].pressed);
    }
    CHECK(app[1].value == 0.25f);
    CHECK(app[4].value == 0.1f);
    CHECK(app[0].time == 3.0);
    // A plain app action on the same kind of control still reports edges.
    CHECK_FALSE(pun::engine::app_action("play").app_value);
    CHECK(pun::engine::app_value_action("x").type == ActionType::app);
}

TEST_CASE("an unlearned CC is a free knob; learned, excluded and non-CC controls are not (issue #131)",
          "[input][mapping]")
{
    using pun::engine::free_knob_action;
    using pun::engine::is_free_knob_cc;
    Mapping m = pun::engine::default_mapping();
    m.bindings.insert(m.bindings.begin(), {"midi:ch1:cc:84", pun::engine::app_value_action("shape_cutoff")});
    m.bindings.insert(m.bindings.begin(), {"midi:ch1:cc:21", pun::engine::app_action("play")});
    m.bindings.insert(m.bindings.begin(), {"midi:ch1:cc:30", pun::engine::parameter_action(7)});
    InputMapper mapper(m);
    std::vector<Command> out;
    std::vector<pun::engine::AppAction> app;
    const auto turn = [&](std::string_view control, float value) {
        app.clear();
        mapper.handle(from(ControlEvent::axis(control, value, 4.0), 2), out, &app);
    };

    // Unlearned: reported with its channel, number and value, every move.
    turn("midi:ch3:cc:20", 64.0f / 127.0f);
    REQUIRE(app.size() == 1);
    CHECK(app[0].name == free_knob_action);
    CHECK(app[0].continuous);
    CHECK(app[0].channel == 3);
    CHECK(app[0].cc == 20);
    CHECK(app[0].value == 64.0f / 127.0f);
    CHECK(app[0].time == 4.0);
    turn("midi:ch3:cc:20", 65.0f / 127.0f);
    CHECK(app.size() == 1);
    // The default mapping's placeholder parameter still goes out.
    turn("midi:ch16:cc:119", 0.5f);
    REQUIRE(app.size() == 1);
    CHECK(app[0].channel == 16);
    CHECK(app[0].cc == 119);

    // Learned (a value action, a press action, an exact parameter): not free.
    turn("midi:ch1:cc:84", 0.5f);
    REQUIRE(app.size() == 1);
    CHECK(app[0].name == "shape_cutoff");
    turn("midi:ch1:cc:21", 0.9f);
    REQUIRE(app.size() == 1);
    CHECK(app[0].name == "play");
    turn("midi:ch1:cc:30", 0.5f);
    CHECK(app.empty());
    // The same number on another channel is not learned.
    turn("midi:ch2:cc:84", 0.5f);
    REQUIRE(app.size() == 1);
    CHECK(app[0].name == free_knob_action);

    // The mod wheel, the pedals and the channel mode messages: never.
    for (int cc : {1, 64, 65, 66, 67, 68, 69, 120, 121, 123, 127}) {
        CHECK_FALSE(is_free_knob_cc(cc));
        turn("midi:ch1:cc:" + std::to_string(cc), 0.5f);
        CHECK(app.empty());
    }
    for (int cc : {0, 2, 7, 63, 70, 119}) {
        CHECK(is_free_knob_cc(cc));
    }
    // Not CCs: notes, pitch, keys, a press on a CC id.
    turn("midi:ch1:pitch", 0.5f);
    CHECK(app.empty());
    app.clear();
    mapper.handle(from(ControlEvent::press("midi:ch1:note:60", 1.0f), 2), out, &app);
    mapper.handle(from(ControlEvent::press("midi:ch1:cc:20", 1.0f), 2), out, &app);
    CHECK(app.empty());
    // With no mapping for CCs at all, still a free knob.
    InputMapper bare(Mapping{});
    app.clear();
    bare.handle(from(ControlEvent::axis("midi:ch1:cc:20", 0.5f), 2), out, &app);
    CHECK(app.size() == 1);

    CHECK(pun::engine::midi_cc_of("midi:ch1:cc:7")->cc == 7);
    CHECK(pun::engine::midi_cc_of("midi:ch12:cc:0")->channel == 12);
    CHECK_FALSE(pun::engine::midi_cc_of("midi:ch1:note:7"));
    CHECK_FALSE(pun::engine::midi_cc_of("midi:ch1:cc:"));
    CHECK_FALSE(pun::engine::midi_cc_of("key:A"));
}

TEST_CASE("the mapper lists the notes held at the input, with their velocity (KEYS readout, issue #79)",
          "[input][mapping]")
{
    InputMapper mapper;
    CHECK(mapper.held().empty());
    (void)handle(mapper, from(ControlEvent::press("key:A", 1.0f), 1));
    (void)handle(mapper, from(ControlEvent::press("midi:ch1:note:64", 0.5f), 2, 7));
    REQUIRE(mapper.held().size() == 2);
    CHECK(mapper.held()[0].note == 60);
    CHECK(mapper.held()[0].control.view() == "key:A");
    CHECK(mapper.held()[0].velocity == Catch::Approx(key_velocity));
    CHECK(mapper.held()[1].note == 64);
    CHECK(mapper.held()[1].device == 7);
    CHECK(mapper.last_velocity() == Catch::Approx(0.5f));
    (void)handle(mapper, from(ControlEvent::release("key:A"), 1));
    REQUIRE(mapper.held().size() == 1);
    CHECK(mapper.held()[0].note == 64);
}

TEST_CASE("a mapping is data: a different table plays different notes, no code change", "[input][mapping]")
{
    Mapping m;
    m.name = "custom";
    m.bindings = {{"key:Q", pun::engine::play_note_action(36, 64)},
                  {"pad:3", pun::engine::play_note_action(38)},
                  {"key:*", pun::engine::play_note_action(50)}, // a catch-all pattern
                  {"key:A", pun::engine::play_note_action(40)}};
    InputMapper mapper(m);
    auto q = handle(mapper, ControlEvent::press("key:Q", 1.0f));
    REQUIRE(q.size() == 1);
    CHECK(is_note_on(q[0], 36));
    CHECK(q[0].payload.note_on.velocity == Catch::Approx(64.0f / 127.0f));
    auto pad = handle(mapper, ControlEvent::press("pad:3", 0.3f));
    REQUIRE(pad.size() == 1);
    CHECK(is_note_on(pad[0], 38));
    CHECK(pad[0].payload.note_on.velocity == 0.3f);
    // An exact binding wins over a pattern listed before it.
    auto a = handle(mapper, ControlEvent::press("key:A", 1.0f));
    REQUIRE(a.size() == 1);
    CHECK(is_note_on(a[0], 40));
    auto z = handle(mapper, ControlEvent::press("key:Z", 1.0f));
    REQUIRE(z.size() == 1);
    CHECK(is_note_on(z[0], 50));
    CHECK(handle(mapper, ControlEvent::press("midi:ch1:note:60", 1.0f)).empty());

    SECTION("replacing the mapping while notes are held keeps their releases right")
    {
        mapper.set_mapping(pun::engine::default_mapping());
        auto off = handle(mapper, ControlEvent::release("key:Q"));
        REQUIRE(off.size() == 1);
        CHECK(is_note_off(off[0], 36));
        auto now_a = handle(mapper, ControlEvent::release("key:A"));
        REQUIRE(now_a.size() == 1);
        CHECK(is_note_off(now_a[0], 40));
        auto c = handle(mapper, ControlEvent::press("key:A", 1.0f));
        REQUIRE(c.size() == 1);
        CHECK(is_note_on(c[0], 60));
    }
}

TEST_CASE("the mapper drives the engine: keys play the sample at the right pitch", "[input][mapping][render]")
{
    Engine engine;
    engine.prepare(48000.0, 128);
    pun::test::publish_a440(engine);

    const auto play = [&](const char* key, int octave_presses) {
        InputMapper m;
        std::vector<Command> out;
        for (int i = 0; i < octave_presses; ++i) {
            m.handle(ControlEvent::press("key:Up", 1.0f), out);
        }
        m.handle(ControlEvent::press(key, 1.0f), out);
        for (const auto& c : out) {
            REQUIRE(engine.push_command(c));
        }
        const auto audio = pun::test::render_seconds(engine, 0.5, {1});
        out.clear();
        m.release_all(out);
        for (const auto& c : out) {
            REQUIRE(engine.push_command(c));
        }
        (void)pun::test::render_seconds(engine, 0.2, {1});
        return audio;
    };

    struct Case {
        const char* key;
        int octaves;
        double note;
    };
    for (const Case c : {Case{"key:H", 0, 69.0}, Case{"key:A", 0, 60.0}, Case{"key:J", 0, 71.0},
                         Case{"key:H", 1, 81.0}, Case{"key:E", 2, 87.0}}) {
        INFO(c.key << " octave +" << c.octaves);
        const auto audio = play(c.key, c.octaves);
        const auto steady = std::span<const float>(audio.channels[0]).subspan(2400, 12000);
        const double f = pun::test::estimate_frequency(steady, 48000.0);
        CHECK(std::abs(pun::test::cents_between(f, pun::test::note_frequency(c.note))) < 2.0);
    }
    CHECK(engine.voices().active_voices() == 0);
}
