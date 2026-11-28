// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// What an instrument import builds (ADR 0223 "Import"; issues #197 SFZ,
// #198 Decent Sampler): a KEYMAP sound's zones (keymap.hpp, ADR 0228), the
// per-sound AMP envelope if the file sets one, a name, and a report of what
// couldn't be mapped. The app (issue #199) shows the report and publishes
// the zones through SamplerZone::keymap / SetSound::keymap.
//
// The zones' samples are at the engine's rate when one was given (frames,
// loops and S / E converted with them), so the keymap plays as is. A zone
// whose sample couldn't be read is left out (and reported).

#include <pun/engine/amp_envelope.hpp>
#include <pun/engine/keymap.hpp>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace pun::platform {

struct ImportResult {
    bool ok = false;            // at least one zone
    std::string error;          // ok false: why ("BAD XML: ...", "NO PLAYABLE SAMPLES: ...")
    std::string name;           // the instrument's name (the file's name without its extension)
    std::filesystem::path path; // the file imported
    std::vector<engine::KeymapZone> zones;               // at most Keymap::max_zones, in play order
    std::optional<engine::AmpEnvelopeSettings> envelope; // the file's AMP envelope; none: keep the track's
    std::vector<std::string> report;                     // what wasn't mapped, one line each
    std::size_t samples = 0;                             // distinct sample files read
    std::uint64_t audio_bytes = 0;                       // those samples as floats, at the engine's rate
};

// Past this much audio the app asks before importing (ADR 0223).
inline constexpr std::uint64_t import_audio_budget_bytes = std::uint64_t{1} << 30;

} // namespace pun::platform
