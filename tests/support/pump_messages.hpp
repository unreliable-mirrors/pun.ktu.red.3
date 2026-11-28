// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// Dispatches the message thread's pending OS messages (JUCE's AsyncUpdater
// and callAsync go through them) until `done` returns true or `timeout`
// passes. JUCE builds without modal loops, so tests that need a real
// message dispatch use this. Call on the JUCE message thread. Windows only.

#include <chrono>
#include <functional>

namespace pun::test {

// True if `done` became true before the timeout.
bool pump_messages_until(const std::function<bool()>& done, std::chrono::steady_clock::duration timeout);

} // namespace pun::test
