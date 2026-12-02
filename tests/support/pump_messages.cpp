// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "support/pump_messages.hpp"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__APPLE__)
// macOS (issue #268): JUCE's message queue and timers are run loop sources
// of the main thread's CFRunLoop; one pass of the run loop runs what is
// pending. (The tests send their input through the peer, not as NSEvents.)
#include <CoreFoundation/CoreFoundation.h>
#else
// JUCE's own step of its dispatch loop (juce_Messaging_linux.cpp, external
// linkage but not in a public header): runs the run loop's pending events
// (JUCE's message queue, X11), or returns false when there are none.
namespace juce::detail {
bool dispatchNextMessageOnSystemQueue(bool returnIfNoPendingMessages);
} // namespace juce::detail
#endif

#include <thread>

namespace pun::test {

bool pump_messages_until(const std::function<bool()>& done, std::chrono::steady_clock::duration timeout)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    for (;;) {
#if defined(_WIN32)
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE) != 0) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
#elif defined(__APPLE__)
        while (CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.0, true) == kCFRunLoopRunHandledSource) {
        }
#else
        while (juce::detail::dispatchNextMessageOnSystemQueue(true)) {
        }
#endif
        if (done()) {
            return true;
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
}

} // namespace pun::test
