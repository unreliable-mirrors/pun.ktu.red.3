// Placeholder so the "slow" label selects something; long renders, stress
// tests and benchmarks go in this executable.

#include <catch2/catch_test_macros.hpp>

TEST_CASE("slow suite placeholder", "[slow]")
{
    SUCCEED("slow suite is wired up");
}
