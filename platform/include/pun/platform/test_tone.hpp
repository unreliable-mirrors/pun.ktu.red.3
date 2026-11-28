// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The app's test sound (issue #5), played across the keyboard by the input
// sources (issue #6) until recorded samples (Phase 2) exist: a generated tone in a one-zone
// snapshot, built off the audio thread and published at startup. Nothing
// plays until a snapshot with a sample is published.

#include <pun/engine/project_snapshot.hpp>

#include <cstdint>
#include <memory>

namespace pun::platform {

// The sample's root key: the note at which the tone sounds at its own pitch.
inline constexpr std::uint8_t test_tone_root_key = 69; // A4, 440 Hz

// A 2 s, 440 Hz tone with a few harmonics, at about -12 dBFS, fading out,
// mapped across the keyboard with root test_tone_root_key. Allocates.
[[nodiscard]] std::unique_ptr<engine::ProjectSnapshot> make_test_tone_snapshot();

} // namespace pun::platform
