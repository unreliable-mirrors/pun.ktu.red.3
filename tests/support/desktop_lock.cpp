// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// One [desktop] test case at a time on this desktop, across processes
// (issue #156). CTest's RESOURCE_LOCK desktop_focus (issue #80) keeps one
// ctest run's [desktop] cases apart, but two worktrees' runs at once still
// opened their windows at the same top-left of the primary display: a point
// covered by another test's window gets no mouse events (0118), so a click
// went nowhere and the test failed under load. Each [desktop] case holds a
// named lock for its run; one that dies leaves it to the next (Windows
// hands an abandoned mutex on).

#include <catch2/catch_test_case_info.hpp>
#include <catch2/reporters/catch_reporter_event_listener.hpp>
#include <catch2/reporters/catch_reporter_registrars.hpp>

#include <juce_core/juce_core.h>

#include <cstdio>
#include <memory>

namespace {

bool is_desktop(const Catch::TestCaseInfo& info)
{
    for (const auto& tag : info.tags) {
        if (juce::String(tag.original.data(), tag.original.size()).equalsIgnoreCase("desktop")) {
            return true;
        }
    }
    return false;
}

class DesktopLock final : public Catch::EventListenerBase {
public:
    using Catch::EventListenerBase::EventListenerBase;

    void testCaseStarting(const Catch::TestCaseInfo& info) override
    {
        if (!is_desktop(info)) {
            return;
        }
        lock_ = std::make_unique<juce::InterProcessLock>("pun.ktu.red.3 desktop tests");
        constexpr int ten_minutes_ms = 10 * 60 * 1000;
        if (!lock_->enter(ten_minutes_ms)) {
            std::fprintf(stderr, "desktop lock: another [desktop] test held it for 10 minutes; going on\n");
            lock_.reset();
        }
    }

    void testCaseEnded(const Catch::TestCaseStats&) override
    {
        if (lock_) {
            lock_->exit();
            lock_.reset();
        }
    }

private:
    std::unique_ptr<juce::InterProcessLock> lock_;
};

} // namespace

CATCH_REGISTER_LISTENER(DesktopLock)
