// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Input mappings as JSON files (issue #6, ADR 0005, 0020): round-trips,
// the default mapping, hand-written files, bad input. Platform test.

#include <pun/engine/input_mapping.hpp>
#include <pun/platform/mapping_file.hpp>

#include <catch2/catch_test_macros.hpp>

using pun::engine::ActionType;
using pun::engine::Mapping;
using pun::platform::mapping_from_json;
using pun::platform::mapping_to_json;

TEST_CASE("the default mapping round-trips through JSON and a file", "[input][mapping][file]")
{
    const Mapping m = pun::engine::default_mapping();
    const auto text = mapping_to_json(m);
    CHECK(text.contains("\"key:A\""));
    CHECK(text.contains(pun::platform::mapping_format_name));
    const auto back = mapping_from_json(text);
    CHECK(back.problems.isEmpty());
    REQUIRE(back.mapping.has_value());
    CHECK(*back.mapping == m);

    juce::TemporaryFile temp(".json");
    REQUIRE(pun::platform::save_mapping_file(m, temp.getFile()));
    const auto loaded = pun::platform::load_mapping_file(temp.getFile());
    REQUIRE(loaded.mapping.has_value());
    CHECK(*loaded.mapping == m);
}

TEST_CASE("a hand-written mapping file is read; unknown fields are ignored", "[input][mapping][file]")
{
    const auto result = mapping_from_json(R"({
        "name": "Drums",
        "octave_range": { "min": -2, "max": 1 },
        "comment": "anything",
        "bindings": [
            { "control": "key:Z", "action": "note", "note": 36, "velocity": 127 },
            { "control": "key:X", "action": "note", "note": 38, "follows_octave": true, "colour": "red" },
            { "control": "midi:*:note:*", "action": "note" },
            { "control": "key:Up", "action": "octave", "delta": 2 },
            { "control": "midi:ch1:cc:1", "action": "parameter", "parameter": 7 },
            { "control": "key:5", "action": "scene", "scene": 5 },
            { "control": "midi:ch1:note:20", "action": "panic" },
            { "control": "midi:ch1:cc:21", "action": "panic_hold" },
            { "control": "key:Escape", "action": "panic", "presses": 2 }
        ]
    })");
    CHECK(result.problems.isEmpty());
    REQUIRE(result.mapping.has_value());
    const Mapping& m = *result.mapping;
    CHECK(m.name == "Drums");
    CHECK(m.octave_min == -2);
    CHECK(m.octave_max == 1);
    REQUIRE(m.bindings.size() == 9);
    CHECK(m.bindings[6].action == pun::engine::panic_action(false)); // issue #53
    CHECK(m.bindings[7].action == pun::engine::panic_action(true));
    CHECK(m.bindings[8].action == pun::engine::panic_action(false, 2));
    CHECK(mapping_from_json(mapping_to_json(m)).mapping == m);
    CHECK(m.bindings[0].action == pun::engine::play_note_action(36, 127, false));
    CHECK(m.bindings[1].action == pun::engine::play_note_action(38, 0, true));
    CHECK(m.bindings[2].action == pun::engine::play_note_action(-1));
    CHECK(m.bindings[3].action == pun::engine::octave_action(2));
    CHECK(m.bindings[4].action == pun::engine::parameter_action(7, false));
    CHECK(m.bindings[5].action == pun::engine::scene_action(5));
}

TEST_CASE("bad bindings are skipped and reported; a bad file gives no mapping", "[input][mapping][file]")
{
    const auto result = mapping_from_json(R"({
        "bindings": [
            { "control": "key:A", "action": "note", "note": 60 },
            { "control": "key:B", "action": "fly" },
            { "control": "key:C", "action": "note", "note": 200 },
            { "control": "key:D", "action": "note", "velocity": "loud" },
            { "action": "note" },
            { "control": "this:control:id:is:far:too:long:to:fit", "action": "note" },
            { "control": "key:Up", "action": "octave" },
            42
        ]
    })");
    REQUIRE(result.mapping.has_value());
    CHECK(result.mapping->bindings.size() == 1);
    CHECK(result.problems.size() == 7);

    CHECK_FALSE(mapping_from_json("{ not json").mapping.has_value());
    CHECK_FALSE(mapping_from_json("[1, 2]").mapping.has_value());
    CHECK_FALSE(mapping_from_json(R"({ "name": "no bindings" })").mapping.has_value());
    CHECK_FALSE(mapping_from_json(R"({ "format": "something else", "bindings": [] })").mapping.has_value());
    CHECK_FALSE(pun::platform::load_mapping_file(juce::File::getCurrentWorkingDirectory().getChildFile(
                                                     "definitely-not-a-mapping-file.json"))
                    .mapping.has_value());

    const auto newer = mapping_from_json(R"({ "version": 99, "bindings": [] })");
    CHECK(newer.mapping.has_value());
    CHECK(newer.problems.size() == 1);
}

TEST_CASE("app actions (MIDI learn, issue #79) round-trip; one without a name is skipped", "[input][mapping][file]")
{
    Mapping m = pun::engine::default_mapping();
    m.bindings.insert(m.bindings.begin(), {"midi:ch1:cc:21", pun::engine::app_action("play")});
    m.bindings.insert(m.bindings.begin(), {"midi:ch2:note:36", pun::engine::app_action("tap")});
    const auto text = mapping_to_json(m);
    CHECK(text.contains("\"app\""));
    CHECK(text.contains("\"play\""));
    const auto back = mapping_from_json(text);
    CHECK(back.problems.isEmpty());
    REQUIRE(back.mapping.has_value());
    CHECK(*back.mapping == m);
    CHECK(back.mapping->bindings[0].action.type == ActionType::app);
    CHECK(back.mapping->bindings[0].action.app == "tap");

    const auto bad = mapping_from_json(R"({ "bindings": [ { "control": "midi:ch1:cc:1", "action": "app" } ] })");
    REQUIRE(bad.mapping.has_value());
    CHECK(bad.mapping->bindings.empty());
    CHECK(bad.problems.size() == 1);
}

TEST_CASE("app value actions (issue #83) round-trip with \"value\": true", "[input][mapping][file]")
{
    Mapping m = pun::engine::default_mapping();
    m.bindings.insert(m.bindings.begin(), {"midi:ch1:cc:74", pun::engine::app_value_action("shape_cutoff")});
    m.bindings.insert(m.bindings.begin(), {"midi:ch1:cc:20", pun::engine::app_action("shape_loop")});
    const auto text = mapping_to_json(m);
    CHECK(text.contains("\"value\""));
    const auto back = mapping_from_json(text);
    CHECK(back.problems.isEmpty());
    REQUIRE(back.mapping.has_value());
    CHECK(*back.mapping == m);
    CHECK_FALSE(back.mapping->bindings[0].action.app_value);
    CHECK(back.mapping->bindings[1].action.app_value);
}

TEST_CASE("the MACROs' JUMP setting (issue #128) round-trips; the K1-K8 bindings too", "[input][mapping][file]")
{
    Mapping m = pun::engine::default_mapping();
    CHECK_FALSE(mapping_to_json(m).contains("macro_jump")); // none: not written
    m.macro_jump = static_cast<std::uint16_t>((1u << 2) | (1u << 15));
    const auto text = mapping_to_json(m);
    CHECK(text.contains("\"macro_jump\""));
    const auto back = mapping_from_json(text);
    CHECK(back.problems.isEmpty());
    REQUIRE(back.mapping.has_value());
    CHECK(*back.mapping == m); // the K bindings (value actions on CC 70-77) included
    CHECK(back.mapping->macro_jump == m.macro_jump);

    // Numbers outside 1-16 are reported and skipped.
    const auto bad = mapping_from_json(R"({ "bindings": [], "macro_jump": [3, 0, 17, "x"] })");
    REQUIRE(bad.mapping.has_value());
    CHECK(bad.mapping->macro_jump == (1u << 2));
    CHECK(bad.problems.size() == 3);
}

TEST_CASE("the CCs each MIDI input has sent (issue #236) round-trip; a file without them loads", "[input][mapping][file]")
{
    Mapping m = pun::engine::default_mapping();
    CHECK_FALSE(mapping_to_json(m).contains("knob_ccs")); // none: not written
    m.knob_ccs = {{"MPK mini 3", {70, 71, 72, 73}}, {"Launch Control XL", {13, 29}}};
    const auto text = mapping_to_json(m);
    CHECK(text.contains("\"knob_ccs\""));
    const auto back = mapping_from_json(text);
    CHECK(back.problems.isEmpty());
    REQUIRE(back.mapping.has_value());
    CHECK(*back.mapping == m);

    // An older file has none: it loads with an empty list.
    const auto old = mapping_from_json(R"({ "bindings": [ { "control": "midi:*:note:*", "action": "note" } ] })");
    REQUIRE(old.mapping.has_value());
    CHECK(old.problems.isEmpty());
    CHECK(old.mapping->knob_ccs.empty());

    // Out-of-range numbers are reported and skipped; the rest sorted, once each.
    const auto bad = mapping_from_json(
        R"({ "bindings": [], "knob_ccs": [ { "input": "X", "ccs": [74, 20, 200, "a", 20] }, 5 ] })");
    REQUIRE(bad.mapping.has_value());
    REQUIRE(bad.mapping->knob_ccs.size() == 1);
    CHECK(bad.mapping->knob_ccs[0].input == "X");
    CHECK(bad.mapping->knob_ccs[0].ccs == std::vector<int>{20, 74});
    CHECK(bad.problems.size() == 3);
}
