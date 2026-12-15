// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// Debug (--demo-learn, --demo-mappings; issue #389, ADR 0402): MIDI learn and
// MAPPINGS... for the manual's pictures, without a MIDI device. The frame
// runs on a made-up mapping with a few learned bindings (a pad controller's
// notes on channel 10, knobs on channel 1), held for the session only:
// nothing is saved to the mapping file. --demo-learn=waiting starts MIDI
// learn with a part picked, waiting for a control. Plain code; no JUCE.

#include <pun/engine/input_mapping.hpp>
#include <pun/ui/top_bar.hpp>

#include <array>
#include <optional>
#include <string>
#include <string_view>

namespace pun::ui::demo_learn {

// The part picked with --demo-learn=waiting: CLICK on the bar, always on
// screen and not in the demo mapping (no FORGET).
inline constexpr std::string_view default_target = bar_action::click;

// --demo-learn=waiting[:<app action>]: the part to pick (the default without
// one); nullopt for anything else.
[[nodiscard]] inline std::optional<std::string> waiting_target(std::string_view arg)
{
    constexpr std::string_view waiting = "waiting";
    if (!arg.starts_with(waiting)) {
        return std::nullopt;
    }
    arg.remove_prefix(waiting.size());
    if (arg.empty()) {
        return std::string(default_target);
    }
    if (arg.front() != ':' || arg.size() == 1) {
        return std::nullopt;
    }
    return std::string(arg.substr(1));
}

struct DemoBinding {
    std::string_view control;
    std::string_view app;
    bool value = false; // a knob: the value every move
};

// The learned bindings: pads (notes 36-43 on channel 10) and knobs (CC 21-24
// on channel 1), as a small pad controller would send them.
inline constexpr std::array<DemoBinding, 10> bindings{{
    {"midi:ch10:note:36", bar_action::play},
    {"midi:ch10:note:37", bar_action::stop},
    {"midi:ch10:note:38", bar_action::tap},
    {"midi:ch10:note:40", "track_mute_1"},
    {"midi:ch10:note:41", "track_mute_2"},
    {"midi:ch10:note:42", "scene_launch_1"},
    {"midi:ch10:note:43", "scene_launch_2"},
    {"midi:ch1:cc:21", "trackfx_fx1_on"},
    {"midi:ch1:cc:22", "mod_m01_lfo_rate", true},
    {"midi:ch1:cc:23", "master_delay_fdbk", true},
}};

// `base` (the default mapping) with the demo's bindings learned.
[[nodiscard]] inline engine::Mapping mapping(engine::Mapping base = engine::default_mapping())
{
    for (const auto& b : bindings) {
        base = learn_binding(std::move(base), b.control, b.app, b.value);
    }
    return base;
}

} // namespace pun::ui::demo_learn
