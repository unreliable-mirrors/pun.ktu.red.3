// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "support/ui_clock.hpp"

#include "UiClock.h"
#include "WindowPlacement.h"

#include <catch2/catch_test_case_info.hpp>
#include <catch2/reporters/catch_reporter_event_listener.hpp>
#include <catch2/reporters/catch_reporter_registrars.hpp>

namespace pun::test {

namespace {

constexpr double start_ms = 1'000'000.0;
double clock_ms = start_ms;

// For every test case in tests_app_fast: the test clock in place of the real
// one, and only the sent keys' own modifiers for Alt+Enter, not the real
// keyboard's (the user's: issue #166). Both back after the case.
class UiSeamsListener final : public Catch::EventListenerBase {
public:
    using Catch::EventListenerBase::EventListenerBase;

    void testCaseStarting(const Catch::TestCaseInfo&) override
    {
        clock_ms = start_ms;
        pun::app::ui_clock::set([] { return clock_ms; });
        pun::app::window_placement::read_real_modifiers(false);
    }

    void testCaseEnded(const Catch::TestCaseStats&) override
    {
        pun::app::ui_clock::set({});
        pun::app::window_placement::read_real_modifiers(true);
    }
};

} // namespace

double ui_clock_ms()
{
    return clock_ms;
}

void advance_ui_clock(double ms)
{
    clock_ms += ms;
}

} // namespace pun::test

CATCH_REGISTER_LISTENER(pun::test::UiSeamsListener)
