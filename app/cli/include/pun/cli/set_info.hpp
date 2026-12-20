// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// punk-render --info (issue #473, ADR 0492, 0495): what a set holds, as one
// line of JSON (JSON Lines: one object per set, no newline inside). Plain
// C++, no JUCE: unit tested in tests_app_fast.
//
//   {"file": "<path>", "version": null, "tempo": 120, "time_signature": "4/4",
//    "rate": 48000,
//    "song": {"bars": 8, "length": "0:16", "seconds": 16},
//    "tracks": [{"number": 1, "name": "KICK", "a": "sample", "b": "none",
//                "muted": false, "soloed": false}, ...],
//    "scenes": [{"number": 1, "name": "INTRO", "bars": 4, "tempo": null}, ...],
//    "chain": [{"scene": 1, "bars": 4, "repeat": 2}, ...],
//    "speech_unsung": [{"track": 3, "sound": "A", "text": "HELLO"}, ...]}
//
// - version: the app version that saved the set; a set file doesn't record
//   it (set.json has its format and "app" only), so null for now.
// - rate: a set holds none (ADR 0493): the rate --rate set renders at.
// - song: the SONG CHAIN played once, as EXPORT's SONG range counts it (the
//   scenes' TEMPOs and ramps); 0 bars, "0:00" for an empty chain. length is
//   EXPORT's m:ss (rounded down), seconds to the millisecond.
// - tracks: as the TRACKS row numbers them (the stems' and --mute's numbers;
//   a set without a row: the engine's tracks). a / b: sample, osc, speech,
//   keymap or none.
// - scenes: from 1, in the grid's order; bars is the scene's length (AUTO:
//   its longest clip's); tempo its TEMPO, null without one.
// - chain: each step's scene (its number in scenes), bars, repeat.
// - speech_unsung: each SPEECH text a sound has no saved render of (its own,
//   or a clip's on its track), silent until it is sung again in the app;
//   track is the row's number (null if the track isn't on the row).

#include <pun/engine/set_state.hpp>

#include <string>
#include <string_view>

namespace pun::cli {

// The set as one JSON line (no trailing newline). `file`: the path shown,
// UTF-8; `rate`: the render rate stated.
[[nodiscard]] std::string set_info_json(const engine::SetState& set, std::string_view file, double rate);

// `s` as a JSON string, quoted and escaped, appended to `out`. UTF-8 passes
// through; a byte that isn't valid UTF-8 becomes U+FFFD.
void append_json_string(std::string& out, std::string_view s);

// A number as JSON: no trailing zeros, at most 3 decimals ("120", "92.5").
[[nodiscard]] std::string json_number(double v);

} // namespace pun::cli
