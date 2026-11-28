// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// MIDI learn: find, list and clear bindings (issue #181, ADR 0206; amends
// 0020, 0104, 0165). Plain code behind the learn strip's WHAT'S MAPPED? line
// and the MAPPINGS... panel, unit tested without a window.
//
// - Words: a control as words ("C2 CH1", "CC 21 CH1", "KEY M"; in the learn
//   strip "C2 (CH1)") and an action as words ("TRACK FX SLOT 1 ON"), from
//   the learn names (trackfx_fx1_on) through a word table.
// - Finding a control's binding as the mapper resolves it (an exact binding
//   first, then the first pattern), and the line the learn strip shows.
// - The list: the learned bindings (every binding the built-in default
//   mapping does not have) sorted MIDI first, then keys; the defaults apart.
// - FORGET of one control, CLEAR LEARNED (the default bindings, the rest of
//   the mapping kept) and RESET ALL (the default mapping).
// - The warning when a learned MIDI note no longer plays notes.
//
// Message thread only.

#include <pun/engine/input_mapping.hpp>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace pun::ui {

// "→" (UTF-8), between a control and its action.
inline constexpr std::string_view mapping_arrow = "\xe2\x86\x92";

// A control id as words. `midi:ch1:note:48` -> "C2 CH1" (C3 = 60),
// `midi:ch1:cc:21` -> "CC 21 CH1", `midi:ch2:pitch` -> "PITCH BEND CH2",
// `midi:ch1:pressure` -> "PRESSURE CH1", `key:M` -> "KEY M", `key:Escape`
// -> "KEY ESC"; patterns: `midi:*:note:*` -> "ANY NOTE ANY CH". With
// `parens` the channel is in brackets ("C2 (CH1)", the learn strip's form).
[[nodiscard]] std::string control_words(std::string_view control, bool parens = false);

// An app action's name as words: "trackfx_fx1_on" -> "TRACK FX SLOT 1 ON",
// "mod_macro_k1" -> "MACRO KNOB K1", "play_stop" -> "PLAY / STOP". `known`
// is false when a part of the name has no entry in the word table (it is
// then shown in capitals as it is); the tests keep every action known.
struct ActionWords {
    std::string text;
    bool known = true;
};
[[nodiscard]] ActionWords app_action_words(std::string_view app);

// Any binding's action as words: an app action as above; a note "NOTE C3"
// (from the control: "PLAYS NOTES"), "OCTAVE +1", "SCENE LAUNCH 3", "PANIC",
// "PANIC HOLD", a placeholder parameter "NOT MAPPED".
[[nodiscard]] std::string action_words(const engine::Action& action);

// True if the built-in default mapping has this very binding.
[[nodiscard]] bool is_default_binding(const engine::Binding& binding);

// One row of the MAPPINGS list.
struct MappingRow {
    std::string control;      // the control id (FORGET's argument)
    std::string control_text; // "C2 CH1"; a double press "KEY ESC ESC"
    std::string action_text;  // "TRACK FX SLOT 1 ON"
    std::string app;          // the app action, if it is one (the bound part)
    bool learned = true;      // false: a default (greyed, not forgotten one by one)
    friend bool operator==(const MappingRow&, const MappingRow&) = default;
};

struct MappingList {
    std::vector<MappingRow> learned;  // MIDI first (by channel, note / CC / pitch / pressure, number), then keys
    std::vector<MappingRow> defaults; // in the default mapping's order
};
[[nodiscard]] MappingList list_mappings(const engine::Mapping& mapping);

// The binding a control resolves to (exact first, then the first matching
// pattern), or nullptr.
[[nodiscard]] const engine::Binding* resolve_binding(const engine::Mapping& mapping, std::string_view control);

// What a control does now, for WHAT'S MAPPED? in the learn strip.
struct ControlInfo {
    enum class Kind : std::uint8_t {
        learned,     // a learned binding: "C2 (CH1) → TRACK FX SLOT 1 ON", FORGET
        builtin,     // a default binding: "CC 70 (CH1) → MACRO KNOB K1 (DEFAULT)"
        plays_notes, // the MIDI notes default: "C2 (CH1) PLAYS NOTES"
        not_mapped,  // nothing (or a placeholder parameter): "CC 21 (CH1) NOT MAPPED"
    };
    Kind kind = Kind::not_mapped;
    std::string control;      // the control id
    std::string control_text; // "C2 (CH1)"
    std::string action_text;  // "TRACK FX SLOT 1 ON" (empty unless bound)
    std::string app;          // the bound app action (the part that flashes), if any
    std::string line;         // the learn strip's line
};
[[nodiscard]] ControlInfo find_control(const engine::Mapping& mapping, std::string_view control);

// `mapping` without the learned bindings of `control` (defaults stay).
[[nodiscard]] engine::Mapping forget_control(engine::Mapping mapping, std::string_view control);
// CLEAR LEARNED: the default mapping's bindings (a default a learned binding
// had replaced comes back); the name, the octave range and the macros'
// PICKUP / JUMP are kept.
[[nodiscard]] engine::Mapping clear_learned(engine::Mapping mapping);
// RESET ALL: the default mapping (PICKUP / JUMP and the octave range too).
[[nodiscard]] engine::Mapping reset_mapping();
// How many learned bindings `mapping` has.
[[nodiscard]] std::size_t learned_count(const engine::Mapping& mapping);

// The warning rule: binding `control` in `before` takes a MIDI note that
// plays notes now (the `midi:*:note:*` default, or any note binding):
// "C2 WON'T PLAY NOTES ANY MORE". Nothing for anything else.
[[nodiscard]] std::optional<std::string> notes_taken_warning(const engine::Mapping& before, std::string_view control);

} // namespace pun::ui
