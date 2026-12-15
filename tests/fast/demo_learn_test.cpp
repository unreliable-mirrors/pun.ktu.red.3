// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// --demo-learn and --demo-mappings (issue #389): the flag's part to pick, and
// the made-up mapping's learned rows in MAPPINGS... (every action in words).

#include <pun/ui/demo_learn.hpp>
#include <pun/ui/mapping_list.hpp>

#include <catch2/catch_test_macros.hpp>

namespace u = pun::ui;
namespace e = pun::engine;

TEST_CASE("demo learn: waiting picks CLICK, or the action named", "[ui][demo-learn]")
{
    CHECK(u::demo_learn::waiting_target("waiting") == std::string(u::bar_action::click));
    CHECK(u::demo_learn::waiting_target("waiting:track_mute_3") == "track_mute_3");
    CHECK_FALSE(u::demo_learn::waiting_target("waiting:"));
    CHECK_FALSE(u::demo_learn::waiting_target("waitingx"));
    CHECK_FALSE(u::demo_learn::waiting_target(""));
    CHECK_FALSE(u::demo_learn::waiting_target("idle"));
}

TEST_CASE("demo learn: the picked part is not learned in the demo mapping", "[ui][demo-learn]")
{
    const auto m = u::demo_learn::mapping();
    CHECK_FALSE(u::learned_tag(m, u::demo_learn::default_target));
    CHECK(u::learned_tag(m, u::bar_action::play) == "N36");
}

TEST_CASE("demo mappings: every binding a learned row, in words, the defaults kept", "[ui][demo-learn]")
{
    const auto m = u::demo_learn::mapping();
    CHECK(u::learned_count(m) == u::demo_learn::bindings.size());
    const auto list = u::list_mappings(m);
    REQUIRE(list.learned.size() == u::demo_learn::bindings.size());
    CHECK(list.defaults == u::list_mappings(e::default_mapping()).defaults);
    for (const auto& row : list.learned) {
        INFO(row.control);
        CHECK(u::app_action_words(row.app).known);
        CHECK_FALSE(row.control_text.empty());
    }
    // MIDI first by channel: channel 1's knobs, then channel 10's pads.
    CHECK(list.learned.front().control_text == "CC 21 CH1");
    CHECK(list.learned.front().action_text == "TRACK FX SLOT 1 ON");
    CHECK(list.learned.back().control.starts_with("midi:ch10:note:"));
    // The knobs are value actions (every move sets them).
    const auto* knob = u::resolve_binding(m, "midi:ch1:cc:22");
    REQUIRE(knob != nullptr);
    CHECK(knob->action.app_value);
}
