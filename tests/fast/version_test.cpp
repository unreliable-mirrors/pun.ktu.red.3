#include <pun/engine/version.hpp>

#include <catch2/catch_test_macros.hpp>

TEST_CASE("engine reports a version", "[engine]")
{
    CHECK_FALSE(pun::engine::version().empty());
}
