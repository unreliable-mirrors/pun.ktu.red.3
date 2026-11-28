// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/engine/version.hpp>

#include <catch2/catch_test_macros.hpp>

TEST_CASE("engine reports a version", "[engine]")
{
    CHECK_FALSE(pun::engine::version().empty());
}
