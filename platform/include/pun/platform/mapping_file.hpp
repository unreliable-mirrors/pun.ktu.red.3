// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// Input mappings as JSON files (ADR 0005, 0020; issue #6). The mapping
// itself is engine data (pun/engine/input_mapping.hpp); this reads and
// writes it. Message thread (or any non-audio thread): it allocates and
// does file I/O.
//
//   {
//     "format": "pun.ktu.red.3 input mapping",
//     "version": 1,
//     "name": "Default",
//     "octave_range": { "min": -4, "max": 4 },
//     "bindings": [
//       { "control": "key:A", "action": "note", "note": 60, "velocity": 100, "follows_octave": true },
//       { "control": "key:Up", "action": "octave", "delta": 1 },
//       { "control": "key:Shift+1", "action": "scene", "scene": 1 },
//       { "control": "midi:*:note:*", "action": "note" },
//       { "control": "midi:*:cc:*", "action": "parameter", "parameter": 4096, "add_control_number": true }
//     ]
//     "macro_jump": [3, 7]   (issue #128: optional; the MACROs M3, M7 JUMP)
//     "knob_ccs": [ { "input": "MPK mini 3", "ccs": [70, 71, 72] } ]
//                            (issue #236: optional; the CCs each MIDI input has sent)
//   }
//
// "note" without "note" takes the note from the control id; without
// "velocity" it uses the device's. Unknown fields are ignored; a binding
// that can't be read is skipped and reported.

#include <pun/engine/input_mapping.hpp>

#include <juce_core/juce_core.h>

#include <optional>

namespace pun::platform {

inline constexpr const char* mapping_format_name = "pun.ktu.red.3 input mapping";
inline constexpr int mapping_format_version = 1;

struct MappingLoadResult {
    std::optional<engine::Mapping> mapping; // empty if the file could not be used at all
    juce::StringArray problems;             // skipped bindings, unreadable values
};

[[nodiscard]] juce::String mapping_to_json(const engine::Mapping& mapping);
[[nodiscard]] MappingLoadResult mapping_from_json(const juce::String& json);

[[nodiscard]] MappingLoadResult load_mapping_file(const juce::File& file);
bool save_mapping_file(const engine::Mapping& mapping, const juce::File& file);

// %APPDATA%/pun.ktu.red.3/input-mapping.json on Windows. The app uses the
// built-in default mapping when it does not exist.
[[nodiscard]] juce::File default_mapping_location();

} // namespace pun::platform
