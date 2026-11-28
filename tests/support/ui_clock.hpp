// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The UI clock in tests_app_fast (issue #166): every test case runs with a
// test clock in place of the real one (app/src/ui/UiClock.h), installed for
// the case and removed after it (support/ui_clock.cpp). It stands still
// unless the test moves it, so a press and its release are a tap however
// long the machine stalls between them, and a long press or a hold happens
// when the test says, not when the scheduler lets 500 ms pass. A test that
// holds a press advances the clock past the hold and lets the control's
// timer run (pump_messages_until).
//
// The same listener has Alt+Enter read only the sent key's own modifiers
// (window_placement::read_real_modifiers(false)): a [desktop] test that
// types holds the OS focus, and a Ctrl the user held meanwhile made the top
// bar's Alt+Enter an AltGr+Enter.

namespace pun::test {

// The test clock's time, in ms (it starts at 1,000,000).
[[nodiscard]] double ui_clock_ms();

// Moves the test clock on by `ms`.
void advance_ui_clock(double ms);

} // namespace pun::test
