// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// MASTER's CUE OUT and the device adapter (issue #104, ADR 0128): the
// outputs MASTER shows (the device's outputs, the cue pair, the other output
// devices the adapter offers and the chosen one) and a pick from MASTER's
// picker handed to the adapter. Message thread.

#include <pun/platform/audio_device_adapter.hpp>
#include <pun/ui/master_tab.hpp>

#include <string>

namespace pun::app {

// The adapter's outputs as MASTER shows them (labels in upper case).
[[nodiscard]] ui::OutputsView cue_outputs_view(platform::AudioDeviceAdapter& adapter);

// Picks `choice` (from ui::cue_output_choices of cue_outputs_view): NONE, a
// pair, or the adapter's device entry with that label. Returns the adapter's
// error (a device that did not open: its cue problem), else empty.
juce::String pick_cue(platform::AudioDeviceAdapter& adapter, const ui::OutputChoice& choice);

// The cue device's problem for the message slot (upper case); empty: none.
[[nodiscard]] std::string cue_problem_text(const platform::DeviceStatus& status);

} // namespace pun::app
