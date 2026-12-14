// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Compile-time half of the "engine has no JUCE" rule, seen from a consumer:
// the tests link only engine (and Catch2), so anything reachable here leaked
// through engine's public usage requirements.

#include <catch2/catch_test_macros.hpp>

#if __has_include(<juce_core/juce_core.h>)
#error "JUCE headers are reachable from a target that links only engine (ADR 0001, 0002)."
#endif

#if __has_include(<pun/platform/platform.hpp>)
#error "platform/ headers are reachable from a target that links only engine (ADR 0001)."
#endif

#if __has_include(<pun/speech/speech.hpp>) || __has_include(<espeak-ng/espeak_ng.h>)
#error "speech/ headers are reachable from a target that links only engine (ADR 0374)."
#endif

TEST_CASE("engine does not expose JUCE or platform headers", "[isolation]")
{
    SUCCEED("checked at compile time");
}
