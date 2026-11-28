// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The message thread's clock for gestures (issue #166): a long press (500
// ms), a hold (VIS, PANIC, MUTE MODE, a tab's peek), TAP's press times and
// the two-step delete's timeout read it, and so does the frame's tick that
// times them against it.
//
// The app reads the real clock (juce::Time::getMillisecondCounterHiRes).
// Tests set their own, so a tap is a tap and a hold is a hold whatever the
// machine's load: a stall between a test's mouse down and up no longer turns
// a tap into a long press, and one during a held press doesn't end it early.
// Message thread only. Timing measurements (paint time, render time) keep
// the real clock.

#include <functional>

namespace pun::app::ui_clock {

// Milliseconds, as getMillisecondCounterHiRes, or the test's clock.
[[nodiscard]] double now_ms();

// A test's clock; an empty function goes back to the real one.
void set(std::function<double()> clock);

} // namespace pun::app::ui_clock
