// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// Debug (issue #388, ADR 0402): what the manual's pictures of SETTINGS and
// the recovery offer show, all made up, so no picture carries the player's
// own device names, MIDI inputs, sets or paths.
//
// - --demo-settings: SETTINGS drawn inside the frame (a snapshot shows it),
//   its device selector on made-up drivers (the app's DemoSettings: two
//   Windows Audio types listing these devices; nothing real is listed or
//   opened), these MIDI inputs instead of the system's, and CUE OUT on the
//   device's outputs 3/4.
// - --demo-recover: the recovery offer for a made-up set; nothing is read,
//   written or deleted (RECOVER and DISCARD find no offer to answer).
//
// Plain code; no JUCE.

#include <pun/ui/demo_device.hpp>
#include <pun/ui/recovery.hpp>

#include <array>
#include <string>
#include <string_view>

namespace pun::ui::demo_settings {

// The devices each made-up driver type lists; the first of each is the one
// open (demo_device::name, as --demo-device says).
inline constexpr std::array<std::string_view, 3> output_devices{demo_device::name, "Speakers", "Headphones"};
inline constexpr std::array<std::string_view, 2> input_devices{demo_device::name, "Microphone"};

// The open device: 4 outputs (a cue pair), demo_device's inputs, rate and
// buffer; the other devices have 2 outputs and 2 inputs.
inline constexpr int device_outputs = 4;
inline constexpr int other_outputs = 2;
inline constexpr std::array<double, 3> sample_rates{44100.0, 48000.0, 96000.0};
inline constexpr std::array<int, 5> buffer_sizes{32, 64, 128, 256, 512};
inline constexpr int cue_pair = 1; // CUE OUT: OUT 3/4

[[nodiscard]] constexpr int outputs_of(std::string_view device) noexcept
{
    return device == demo_device::name ? device_outputs : other_outputs;
}

// The MIDI inputs SETTINGS lists instead of the system's, and whether each
// is on.
struct MidiInput {
    std::string_view name;
    bool on = false;
};
inline constexpr std::array<MidiInput, 3> midi_inputs{
    MidiInput{"Keys 49", true}, MidiInput{"Pad Controller", true}, MidiInput{"Foot Switch", false}};

// --demo-recover: the offer's set and time.
inline constexpr std::string_view recover_set = "Late Set";
inline constexpr std::string_view recover_time = "23:41";
[[nodiscard]] inline std::string recover_offer()
{
    return recovery_offer_text(recover_set, recover_time); // "RECOVER LATE SET (23:41)"
}

} // namespace pun::ui::demo_settings
