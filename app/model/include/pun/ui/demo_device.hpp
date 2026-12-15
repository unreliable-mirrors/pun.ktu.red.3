// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// Debug (--demo-device, issue #384, ADR 0402): the frame as if an audio
// device were open, for the manual's pictures, which run with --driver=none.
// No device opens: the app leaves out the NO AUDIO DEVICE message, reports
// this device's inputs, rate and buffer, and the view model makes up its
// CPU load (ViewModel::use_demo_device). Plain code; no JUCE.

#include <cmath>
#include <string_view>

namespace pun::ui::demo_device {

inline constexpr std::string_view name = "Audio Interface";
// The platform's usual driver type, as JUCE names it (issue #387).
#if defined(_WIN32)
inline constexpr std::string_view driver_type = "Windows Audio";
#elif defined(__APPLE__)
inline constexpr std::string_view driver_type = "CoreAudio";
#else
inline constexpr std::string_view driver_type = "ALSA";
#endif
inline constexpr double sample_rate = 48000.0;
inline constexpr int buffer_size = 128;
inline constexpr int input_channels = 2;

// The bar's line once the device has opened or opening ended: none (empty)
// while one is open, or with --demo-device.
inline constexpr std::string_view no_device_message = "NO AUDIO DEVICE: SETTINGS IN THE LOGO MENU";
[[nodiscard]] constexpr std::string_view opened_message(bool device_open, bool demo) noexcept
{
    return device_open || demo ? std::string_view{} : no_device_message;
}

// A callback's load at `seconds` into the run: about 9-17% of the budget,
// moving slowly, never near HIGH (0.70).
[[nodiscard]] inline float load(double seconds) noexcept
{
    const double slow = std::sin(seconds * 0.37) * 0.03;
    const double fast = std::sin(seconds * 2.9 + 1.3) * 0.015;
    return static_cast<float>(0.13 + slow + fast);
}

} // namespace pun::ui::demo_device
