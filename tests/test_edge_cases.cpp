#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <random>
#include <unordered_set>
#include <vector>

#include "lob/engine.hpp"
#include "lob/order_book.hpp"
#include "lob/types.hpp"

using namespace lob;

// ----------------------------------------------------------------------------
// Correctness-hardening pass.
//
// This file pins down the awkward boundary behaviours — duplicate ids, invalid
// orders, exact-touch crossing, full sweeps, FIFO under load, cancel/resubmit
// lifecycle — and finishes with a property/fuzz test that hammers the engine
// with thousands of random valid operations, asserting the book's structural
// invariants after EVERY one via OrderBook::check_invariants() (the debug-only
// auditor). Run the suite in Debug to exercise that auditor for real; in a
// release build it compiles out to `true` (see order_book.hpp).
// ----------------------------------------------------------------------------

// ----------------------------------------------------------------------------
// Duplicate live id (self-trade / id-reuse policy).
// ----------------------------------------------------------------------------

TEST_CASE("a duplicate live order id is rejected with no mutation",
          "[edge][selftrade]") {
    MatchingEngine engine;

    auto first = engine.submit_limit(1, Side::Buy, 100, 5);
    REQUIRE(first.status == OrderStatus::Resting);

    // Re-using id 1 while it is still resting is rejected outright: it must NOT
    // trade against the resting order, overwrite it, or rest a second node.
    auto dup = engine.submit_limit(1, Side::Sell, 100, 5);
    REQUIRE(dup.status == OrderStatus::Rejected);
    REQUIRE(dup.fills.empty());
    REQUIRE(dup.remaining_quantity == 5);

    // The original order is untouched and no ask appeared.
    REQUIRE(engine.book().best_bid() == 100);
    REQUIRE_FALSE(engine.book().best_ask().has_value());
    REQUIRE(engine.book().volume_at(Side::Buy, 100) == 5);
    REQUIRE(engine.book().depth(Side::Buy) == 1);
    REQUIRE(engine.book().check_invariants());
}

TEST_CASE("a duplicate live id is rejected for market orders too",
          "[edge][selftrade][market]") {
    MatchingEngine engine;
    engine.submit_limit(1, Side::Sell, 100, 5);  // resting ask, id 1
    engine.submit_limit(2, Side::Buy, 90, 5);     // resting bid, id 2

    // A market order re-using a live id is rejected before it can cross.
    auto m = engine.submit_market(1, Side::Buy, 5);
    REQUIRE(m.status == OrderStatus::Rejected);
    REQUIRE(m.fills.empty());
    REQUIRE(engine.book().best_ask() == 100);
    REQUIRE(engine.book().check_invariants());
}

TEST_CASE("cancel then resubmit the same id is allowed", "[edge][selftrade]") {
    MatchingEngine engine;
    engine.submit_limit(1, Side::Buy, 100, 5);
    REQUIRE(engine.cancel(1));
    REQUIRE_FALSE(engine.book().contains(1));

    // The id is free again the instant the order leaves the book.
    auto again = engine.submit_limit(1, Side::Sell, 101, 3);
    REQUIRE(again.status == OrderStatus::Resting);
    REQUIRE(engine.book().best_ask() == 101);
    REQUIRE(engine.book().contains(1));
    REQUIRE(engine.book().check_invariants());
}

TEST_CASE("an id frees up after being fully filled and can be reused",
          "[edge][selftrade]") {
    MatchingEngine engine;
    engine.submit_limit(1, Side::Sell, 100, 5);
    engine.submit_limit(2, Side::Buy, 100, 5);  // fully fills id 1
    REQUIRE_FALSE(engine.book().contains(1));

    // id 1 is no longer live, so it can rest a brand-new order.
    auto reuse = engine.submit_limit(1, Side::Buy, 99, 4);
    REQUIRE(reuse.status == OrderStatus::Resting);
    REQUIRE(engine.book().best_bid() == 99);
    REQUIRE(engine.book().check_invariants());
}

// ----------------------------------------------------------------------------
// Invalid orders: zero/negative quantity, non-positive price -> Rejected.
// ----------------------------------------------------------------------------

TEST_CASE("a zero-quantity limit order is rejected with no mutation",
          "[edge][validation]") {
    MatchingEngine engine;
    engine.submit_limit(1, Side::Buy, 100, 5);

    auto z = engine.submit_limit(2, Side::Sell, 100, 0);
    REQUIRE(z.status == OrderStatus::Rejected);
    REQUIRE(z.fills.empty());
    REQUIRE(z.remaining_quantity == 0);

    // No fill against the resting bid, no new node.
    REQUIRE(engine.book().best_bid() == 100);
    REQUIRE(engine.book().volume_at(Side::Buy, 100) == 5);
    REQUIRE_FALSE(engine.book().contains(2));
    REQUIRE(engine.book().check_invariants());
}

TEST_CASE("a non-positive price is rejected with no mutation",
          "[edge][validation]") {
    MatchingEngine engine;

    auto zero_price = engine.submit_limit(1, Side::Buy, 0, 5);
    REQUIRE(zero_price.status == OrderStatus::Rejected);

    auto neg_price = engine.submit_limit(2, Side::Buy, -5, 5);
    REQUIRE(neg_price.status == OrderStatus::Rejected);

    // Nothing rested on either side.
    REQUIRE_FALSE(engine.book().best_bid().has_value());
    REQUIRE_FALSE(engine.book().best_ask().has_value());
    REQUIRE(engine.book().depth(Side::Buy) == 0);
    REQUIRE_FALSE(engine.book().contains(1));
    REQUIRE_FALSE(engine.book().contains(2));
    REQUIRE(engine.book().check_invariants());
}

TEST_CASE("a zero-quantity market order is rejected with no mutation",
          "[edge][validation][market]") {
    MatchingEngine engine;
    engine.submit_limit(1, Side::Sell, 100, 5);

    auto m = engine.submit_market(2, Side::Buy, 0);
    REQUIRE(m.status == OrderStatus::Rejected);
    REQUIRE(m.fills.empty());

    REQUIRE(engine.book().best_ask() == 100);
    REQUIRE(engine.book().volume_at(Side::Sell, 100) == 5);
    REQUIRE(engine.book().check_invariants());
}

TEST_CASE("a modify to a non-positive price or zero qty is rejected, no mutation",
          "[edge][validation][modify]") {
    MatchingEngine engine;
    engine.submit_limit(1, Side::Buy, 100, 5);

    auto zero_qty = engine.modify(1, 100, 0);
    REQUIRE(zero_qty.status == OrderStatus::Rejected);

    auto bad_price = engine.modify(1, 0, 5);
    REQUIRE(bad_price.status == OrderStatus::Rejected);

    auto neg_price = engine.modify(1, -1, 5);
    REQUIRE(neg_price.status == OrderStatus::Rejected);

    // The original resting order is completely untouched by the rejected
    // modifies — crucially, the cancel-and-resubmit path never half-applied.
    REQUIRE(engine.book().best_bid() == 100);
    REQUIRE(engine.book().volume_at(Side::Buy, 100) == 5);
    REQUIRE(engine.book().contains(1));
    REQUIRE(engine.book().check_invariants());
}

// ----------------------------------------------------------------------------
// Crossing exactly at the touch.
// ----------------------------------------------------------------------------

TEST_CASE("an incoming price equal to the best opposite price matches",
          "[edge]") {
    MatchingEngine engine;

    // Buy crossing an ask at the same price.
    engine.submit_limit(1, Side::Sell, 100, 5);
    auto buy = engine.submit_limit(2, Side::Buy, 100, 5);
    REQUIRE(buy.status == OrderStatus::Filled);
    REQUIRE(buy.fills.size() == 1);
    REQUIRE(buy.fills[0].price == 100);
    REQUIRE(buy.fills[0].quantity == 5);

    // Sell crossing a bid at the same price (symmetric).
    engine.submit_limit(3, Side::Buy, 100, 5);
    auto sell = engine.submit_limit(4, Side::Sell, 100, 5);
    REQUIRE(sell.status == OrderStatus::Filled);
    REQUIRE(sell.fills.size() == 1);
    REQUIRE(sell.fills[0].price == 100);

    REQUIRE_FALSE(engine.book().best_bid().has_value());
    REQUIRE_FALSE(engine.book().best_ask().has_value());
    REQUIRE(engine.book().check_invariants());
}

// ----------------------------------------------------------------------------
// Sweeping the whole book to empty.
// ----------------------------------------------------------------------------

TEST_CASE("sweeping the entire book leaves best prices nullopt and depth 0",
          "[edge]") {
    MatchingEngine engine;
    engine.submit_limit(1, Side::Sell, 100, 5);
    engine.submit_limit(2, Side::Sell, 101, 5);
    engine.submit_limit(3, Side::Sell, 102, 5);

    // Take exactly the whole book.
    auto buy = engine.submit_limit(10, Side::Buy, 102, 15);
    REQUIRE(buy.status == OrderStatus::Filled);
    REQUIRE(buy.remaining_quantity == 0);

    REQUIRE_FALSE(engine.book().best_bid().has_value());
    REQUIRE_FALSE(engine.book().best_ask().has_value());
    REQUIRE(engine.book().depth(Side::Buy) == 0);
    REQUIRE(engine.book().depth(Side::Sell) == 0);
    REQUIRE(engine.book().volume_at(Side::Sell, 100) == 0);
    REQUIRE(engine.book().check_invariants());
}

// ----------------------------------------------------------------------------
// Many orders at one price then a single big sweep: FIFO respected throughout.
// ----------------------------------------------------------------------------

TEST_CASE("many orders at one price then a single sweep respects FIFO",
          "[edge]") {
    MatchingEngine engine;

    constexpr int kN = 64;
    for (int i = 1; i <= kN; ++i) {
        engine.submit_limit(static_cast<OrderId>(i), Side::Sell, 100, 2);
    }
    REQUIRE(engine.book().volume_at(Side::Sell, 100) == 2 * kN);
    REQUIRE(engine.book().check_invariants());

    // One big marketable buy takes every unit; fills must come out in arrival
    // (id) order, each for the full 2 units.
    auto buy = engine.submit_limit(1000, Side::Buy, 100, 2 * kN);
    REQUIRE(buy.status == OrderStatus::Filled);
    REQUIRE(buy.fills.size() == static_cast<std::size_t>(kN));
    for (int i = 0; i < kN; ++i) {
        REQUIRE(buy.fills[i].resting_id == static_cast<OrderId>(i + 1));
        REQUIRE(buy.fills[i].quantity == 2);
    }

    REQUIRE_FALSE(engine.book().best_ask().has_value());
    REQUIRE(engine.book().check_invariants());
}

// ----------------------------------------------------------------------------
// Cancel lifecycle.
// ----------------------------------------------------------------------------

TEST_CASE("cancel of an already-filled id returns false", "[edge][cancel]") {
    MatchingEngine engine;
    engine.submit_limit(1, Side::Sell, 100, 5);
    engine.submit_limit(2, Side::Buy, 100, 5);  // fully fills id 1
    REQUIRE_FALSE(engine.book().contains(1));

    REQUIRE_FALSE(engine.cancel(1));   // nothing left to cancel
    REQUIRE_FALSE(engine.cancel(999));  // never-seen id
    REQUIRE(engine.book().check_invariants());
}

// ----------------------------------------------------------------------------
// Property / fuzz test: thousands of random valid operations, invariants after
// each. This is the safety net that catches the structural corruption the
// targeted cases above can't anticipate.
// ----------------------------------------------------------------------------

TEST_CASE("fuzz: random valid operations preserve all book invariants",
          "[edge][fuzz]") {
    MatchingEngine engine;
    std::mt19937_64 rng(0xC0FFEEULL);  // fixed seed -> reproducible failures.

    OrderId next_id = 1;
    // Ids we believe are currently resting, so cancel/modify mostly hit live
    // orders. It may hold stale ids (an order can be filled out from under us by
    // a later aggressor); cancel/modify of a non-live id is a graceful no-op,
    // and we prune entries we observe to have left the book.
    std::vector<OrderId> live;

    auto pick_price = [&]() -> Price {
        return static_cast<Price>(95 + (rng() % 11));  // 95..105, lots of crosses
    };
    auto pick_qty = [&]() -> Quantity {
        return static_cast<Quantity>(1 + (rng() % 10));  // 1..10
    };
    auto pick_side = [&]() -> Side {
        return (rng() & 1ULL) ? Side::Buy : Side::Sell;
    };

    constexpr int kOps = 8000;
    for (int op = 0; op < kOps; ++op) {
        const std::uint64_t choice = rng() % 100;

        if (choice < 50) {
            // Submit a limit order with a random TIF.
            const OrderId id = next_id++;
            const Side side = pick_side();
            const int t = static_cast<int>(rng() % 3);
            const TimeInForce tif = (t == 0)   ? TimeInForce::GTC
                                    : (t == 1) ? TimeInForce::IOC
                                               : TimeInForce::FOK;
            engine.submit_limit(id, side, pick_price(), pick_qty(), tif);
            if (engine.book().contains(id)) {
                live.push_back(id);
            }
        } else if (choice < 65) {
            // Submit a market order (never rests).
            engine.submit_market(next_id++, pick_side(), pick_qty());
        } else if (choice < 82) {
            // Cancel a (probably) live order.
            if (!live.empty()) {
                const std::size_t k = rng() % live.size();
                engine.cancel(live[k]);
                live.erase(live.begin() + static_cast<std::ptrdiff_t>(k));
            }
        } else {
            // Modify a (probably) live order; it may re-rest, fill, or leave.
            if (!live.empty()) {
                const std::size_t k = rng() % live.size();
                const OrderId id = live[k];
                engine.modify(id, pick_price(), pick_qty());
                if (!engine.book().contains(id)) {
                    live.erase(live.begin() + static_cast<std::ptrdiff_t>(k));
                }
            }
        }

        // The structural invariants must hold after EVERY operation:
        //   * each level's total_qty == summed remaining qty of its orders,
        //   * best_bid < best_ask whenever both sides exist,
        //   * id index size == number of resting orders,
        //   * every index entry points at an order actually present in a level.
        REQUIRE(engine.book().check_invariants());
    }

    // Belt-and-braces: assert the never-crossed property directly through the
    // public API too, so it is verified even in a release build where
    // check_invariants() compiles out to `true`.
    const auto bid = engine.book().best_bid();
    const auto ask = engine.book().best_ask();
    if (bid.has_value() && ask.has_value()) {
        REQUIRE(*bid < *ask);
    }
}
