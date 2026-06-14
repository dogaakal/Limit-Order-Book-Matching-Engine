#include <catch2/catch_test_macros.hpp>

#include "lob/version.hpp"

// Trivial end-to-end smoke test to confirm the test pipeline works.
TEST_CASE("arithmetic sanity", "[smoke]") {
    REQUIRE(1 + 1 == 2);
}

TEST_CASE("library is linkable", "[smoke]") {
    REQUIRE(lob::version_major >= 0);
}
