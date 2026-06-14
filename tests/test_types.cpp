#include <catch2/catch_test_macros.hpp>

#include "lob/types.hpp"

// Minimal checks: the core domain types construct with sensible defaults.
TEST_CASE("Order has zeroed defaults", "[types]") {
    lob::Order o{};
    REQUIRE(o.id == 0);
    REQUIRE(o.side == lob::Side::Buy);
    REQUIRE(o.type == lob::OrderType::Limit);
    REQUIRE(o.tif == lob::TimeInForce::GTC);
    REQUIRE(o.price == 0);
    REQUIRE(o.quantity == 0);
    REQUIRE(o.original_quantity == 0);
    REQUIRE(o.sequence == 0);
}

TEST_CASE("Trade has zeroed defaults", "[types]") {
    lob::Trade t{};
    REQUIRE(t.aggressor_id == 0);
    REQUIRE(t.resting_id == 0);
    REQUIRE(t.price == 0);
    REQUIRE(t.quantity == 0);
    REQUIRE(t.sequence == 0);
}

TEST_CASE("OrderResult defaults to no fills and Rejected", "[types]") {
    lob::OrderResult r{};
    REQUIRE(r.id == 0);
    REQUIRE(r.fills.empty());
    REQUIRE(r.remaining_quantity == 0);
    REQUIRE(r.status == lob::OrderStatus::Rejected);
}
