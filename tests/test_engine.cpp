#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <optional>
#include <utility>
#include <vector>

#include "lob/engine.hpp"
#include "lob/order_book.hpp"
#include "lob/types.hpp"

using namespace lob;

// ----------------------------------------------------------------------------
// These tests are the heart of the project: they pin down price-time priority
// to the trade. Each one rests some liquidity, submits an aggressor, and checks
// the exact sequence, price and size of every print as well as the residual
// book state.
// ----------------------------------------------------------------------------

TEST_CASE("resting buy fully filled by a crossing sell at the resting price",
          "[engine]") {
    MatchingEngine engine;

    // Passive buy rests; nothing to cross yet.
    auto rest = engine.submit_limit(1, Side::Buy, 100, 10);
    REQUIRE(rest.status == OrderStatus::Resting);
    REQUIRE(rest.fills.empty());
    REQUIRE(rest.remaining_quantity == 10);
    REQUIRE(engine.book().best_bid() == 100);

    // Crossing sell at the same size: a single full fill at the RESTING price.
    auto sell = engine.submit_limit(2, Side::Sell, 100, 10);
    REQUIRE(sell.status == OrderStatus::Filled);
    REQUIRE(sell.remaining_quantity == 0);
    REQUIRE(sell.fills.size() == 1);

    const Trade& t = sell.fills.front();
    REQUIRE(t.aggressor_id == 2);
    REQUIRE(t.resting_id == 1);
    REQUIRE(t.price == 100);
    REQUIRE(t.quantity == 10);

    // Book is now empty on both sides.
    REQUIRE_FALSE(engine.book().best_bid().has_value());
    REQUIRE_FALSE(engine.book().best_ask().has_value());
    REQUIRE_FALSE(engine.book().contains(1));
}

TEST_CASE("a sell that does not cross simply rests, no trades", "[engine]") {
    MatchingEngine engine;
    engine.submit_limit(1, Side::Buy, 100, 5);

    // Ask above the best bid: no cross.
    auto res = engine.submit_limit(2, Side::Sell, 101, 5);
    REQUIRE(res.status == OrderStatus::Resting);
    REQUIRE(res.fills.empty());
    REQUIRE(res.remaining_quantity == 5);
    REQUIRE(engine.book().best_bid() == 100);
    REQUIRE(engine.book().best_ask() == 101);
}

TEST_CASE("an order into an empty book just rests", "[engine]") {
    MatchingEngine engine;
    auto res = engine.submit_limit(7, Side::Buy, 100, 3);
    REQUIRE(res.status == OrderStatus::Resting);
    REQUIRE(res.fills.empty());
    REQUIRE(res.remaining_quantity == 3);
    REQUIRE(engine.book().best_bid() == 100);
    REQUIRE(engine.book().contains(7));
}

TEST_CASE("time priority: same price fills in arrival order", "[engine]") {
    MatchingEngine engine;
    // Three sells resting at the same price; ids ordered by arrival.
    engine.submit_limit(1, Side::Sell, 100, 5);
    engine.submit_limit(2, Side::Sell, 100, 5);
    engine.submit_limit(3, Side::Sell, 100, 5);

    // A buy large enough to take the first two and part of the third.
    auto buy = engine.submit_limit(10, Side::Buy, 100, 12);
    REQUIRE(buy.status == OrderStatus::Filled);
    REQUIRE(buy.fills.size() == 3);

    // FIFO: order 1 first, then 2, then a partial 2 units off order 3.
    REQUIRE(buy.fills[0].resting_id == 1);
    REQUIRE(buy.fills[0].quantity == 5);
    REQUIRE(buy.fills[1].resting_id == 2);
    REQUIRE(buy.fills[1].quantity == 5);
    REQUIRE(buy.fills[2].resting_id == 3);
    REQUIRE(buy.fills[2].quantity == 2);

    // Order 3 keeps its place with 3 left; 1 and 2 are gone.
    REQUIRE(engine.book().volume_at(Side::Sell, 100) == 3);
    REQUIRE_FALSE(engine.book().contains(1));
    REQUIRE_FALSE(engine.book().contains(2));
    REQUIRE(engine.book().contains(3));
}

TEST_CASE("price priority: better-priced asks fill before worse ones",
          "[engine]") {
    MatchingEngine engine;
    // Rest asks out of price order to prove the book sorts them.
    engine.submit_limit(1, Side::Sell, 102, 5);
    engine.submit_limit(2, Side::Sell, 100, 5);  // best (lowest)
    engine.submit_limit(3, Side::Sell, 101, 5);

    // Buy willing to pay up to 102 for 11 units.
    auto buy = engine.submit_limit(10, Side::Buy, 102, 11);
    REQUIRE(buy.status == OrderStatus::Filled);
    REQUIRE(buy.fills.size() == 3);

    // Cheapest first: 100, then 101, then 1 unit at 102.
    REQUIRE(buy.fills[0].resting_id == 2);
    REQUIRE(buy.fills[0].price == 100);
    REQUIRE(buy.fills[0].quantity == 5);
    REQUIRE(buy.fills[1].resting_id == 3);
    REQUIRE(buy.fills[1].price == 101);
    REQUIRE(buy.fills[1].quantity == 5);
    REQUIRE(buy.fills[2].resting_id == 1);
    REQUIRE(buy.fills[2].price == 102);
    REQUIRE(buy.fills[2].quantity == 1);

    // Only 4 units remain at the worst level (102).
    REQUIRE(engine.book().best_ask() == 102);
    REQUIRE(engine.book().volume_at(Side::Sell, 102) == 4);
}

TEST_CASE("price improvement: aggressor trades at the resting price", "[engine]") {
    MatchingEngine engine;
    // A generous resting sell at 100.
    engine.submit_limit(1, Side::Sell, 100, 5);

    // Buyer is willing to pay up to 105, but the maker price is 100, so the
    // buyer is improved: the print is at 100, not 105.
    auto buy = engine.submit_limit(2, Side::Buy, 105, 5);
    REQUIRE(buy.status == OrderStatus::Filled);
    REQUIRE(buy.fills.size() == 1);
    REQUIRE(buy.fills[0].price == 100);
    REQUIRE(buy.fills[0].quantity == 5);

    // Symmetric case: a seller crossing a higher resting bid prints at the bid.
    engine.submit_limit(3, Side::Buy, 100, 5);
    auto sell = engine.submit_limit(4, Side::Sell, 95, 5);
    REQUIRE(sell.status == OrderStatus::Filled);
    REQUIRE(sell.fills.size() == 1);
    REQUIRE(sell.fills[0].price == 100);  // resting bid price, not 95.
}

TEST_CASE("large order sweeps multiple levels in price-then-time order",
          "[engine]") {
    MatchingEngine engine;
    // Build a layered ask book. Level 100 has two orders (time priority test
    // within the level), then 101 and 102.
    engine.submit_limit(1, Side::Sell, 100, 4);  // seq 1
    engine.submit_limit(2, Side::Sell, 100, 4);  // seq 2 (same level, later)
    engine.submit_limit(3, Side::Sell, 101, 5);
    engine.submit_limit(4, Side::Sell, 102, 5);

    // Sweep 16 of the 18 resting units with a single marketable buy.
    auto buy = engine.submit_limit(10, Side::Buy, 102, 16);
    REQUIRE(buy.status == OrderStatus::Filled);
    REQUIRE(buy.remaining_quantity == 0);
    REQUIRE(buy.fills.size() == 4);

    // Exact order of execution: 100/id1, 100/id2, 101/id3, then 3 units 102/id4.
    REQUIRE(buy.fills[0].resting_id == 1);
    REQUIRE(buy.fills[0].price == 100);
    REQUIRE(buy.fills[0].quantity == 4);
    REQUIRE(buy.fills[1].resting_id == 2);
    REQUIRE(buy.fills[1].price == 100);
    REQUIRE(buy.fills[1].quantity == 4);
    REQUIRE(buy.fills[2].resting_id == 3);
    REQUIRE(buy.fills[2].price == 101);
    REQUIRE(buy.fills[2].quantity == 5);
    REQUIRE(buy.fills[3].resting_id == 4);
    REQUIRE(buy.fills[3].price == 102);
    REQUIRE(buy.fills[3].quantity == 3);

    // Levels 100 and 101 are gone; 102 has 2 units left and is the best ask.
    REQUIRE_FALSE(engine.book().contains(1));
    REQUIRE_FALSE(engine.book().contains(3));
    REQUIRE(engine.book().best_ask() == 102);
    REQUIRE(engine.book().volume_at(Side::Sell, 102) == 2);
    REQUIRE(engine.book().depth(Side::Sell) == 1);
}

TEST_CASE("partial aggressor consumes the book then rests the remainder",
          "[engine]") {
    MatchingEngine engine;
    engine.submit_limit(1, Side::Sell, 100, 5);
    engine.submit_limit(2, Side::Sell, 101, 5);

    // Buy 20 but only 10 is available at/under the limit; the rest rests as a
    // bid at the limit price.
    auto buy = engine.submit_limit(10, Side::Buy, 101, 20);
    REQUIRE(buy.status == OrderStatus::PartiallyFilled);
    REQUIRE(buy.fills.size() == 2);
    REQUIRE(buy.remaining_quantity == 10);

    // Asks are gone; the leftover 10 now rests as the best bid at 101.
    REQUIRE_FALSE(engine.book().best_ask().has_value());
    REQUIRE(engine.book().best_bid() == 101);
    REQUIRE(engine.book().volume_at(Side::Buy, 101) == 10);
    REQUIRE(engine.book().contains(10));
}

TEST_CASE("a partial fill stops at the limit and rests the rest", "[engine]") {
    MatchingEngine engine;
    // One cheap ask, one above the buyer's limit.
    engine.submit_limit(1, Side::Sell, 100, 4);
    engine.submit_limit(2, Side::Sell, 105, 10);

    // Buyer pays up to 100 for 10: takes the 4 at 100, won't reach into 105.
    auto buy = engine.submit_limit(10, Side::Buy, 100, 10);
    REQUIRE(buy.status == OrderStatus::PartiallyFilled);
    REQUIRE(buy.fills.size() == 1);
    REQUIRE(buy.fills[0].price == 100);
    REQUIRE(buy.fills[0].quantity == 4);
    REQUIRE(buy.remaining_quantity == 6);

    // 6 rests as a bid at 100; the 105 ask is untouched.
    REQUIRE(engine.book().best_bid() == 100);
    REQUIRE(engine.book().volume_at(Side::Buy, 100) == 6);
    REQUIRE(engine.book().best_ask() == 105);
    REQUIRE(engine.book().volume_at(Side::Sell, 105) == 10);
}

TEST_CASE("aggressor sequence is monotonic and stamped on every fill",
          "[engine]") {
    MatchingEngine engine;
    engine.submit_limit(1, Side::Sell, 100, 5);  // seq 1
    engine.submit_limit(2, Side::Sell, 100, 5);  // seq 2

    // This buy is the 3rd order submitted, so its sequence is 3, and every
    // print it generates carries that aggressor sequence.
    auto buy = engine.submit_limit(3, Side::Buy, 100, 10);
    REQUIRE(buy.fills.size() == 2);
    REQUIRE(buy.fills[0].sequence == 3);
    REQUIRE(buy.fills[1].sequence == 3);
}

// ----------------------------------------------------------------------------
// Order types and time-in-force: MARKET, IOC, FOK.
// ----------------------------------------------------------------------------

TEST_CASE("market buy sweeps the ask side and cancels the dry-book remainder",
          "[engine][market]") {
    MatchingEngine engine;
    // A layered ask book: 5 @ 100, 5 @ 101, 5 @ 102 = 15 units total.
    engine.submit_limit(1, Side::Sell, 100, 5);
    engine.submit_limit(2, Side::Sell, 101, 5);
    engine.submit_limit(3, Side::Sell, 102, 5);

    // Market buy for 20 — more than the book holds. It sweeps every level at
    // its resting price, then the remainder is cancelled (a market order never
    // rests), leaving the book empty on the ask side.
    auto buy = engine.submit_market(10, Side::Buy, 20);
    REQUIRE(buy.status == OrderStatus::PartiallyFilled);
    REQUIRE(buy.remaining_quantity == 5);  // 20 wanted - 15 available
    REQUIRE(buy.fills.size() == 3);

    // Swept cheapest-first, each at the resting price.
    REQUIRE(buy.fills[0].price == 100);
    REQUIRE(buy.fills[0].quantity == 5);
    REQUIRE(buy.fills[1].price == 101);
    REQUIRE(buy.fills[1].quantity == 5);
    REQUIRE(buy.fills[2].price == 102);
    REQUIRE(buy.fills[2].quantity == 5);

    // Remainder did NOT rest: the book is empty on both sides.
    REQUIRE_FALSE(engine.book().best_ask().has_value());
    REQUIRE_FALSE(engine.book().best_bid().has_value());
    REQUIRE_FALSE(engine.book().contains(10));
}

TEST_CASE("market buy fully filled by the book takes the best prices",
          "[engine][market]") {
    MatchingEngine engine;
    engine.submit_limit(1, Side::Sell, 100, 5);
    engine.submit_limit(2, Side::Sell, 101, 5);

    // Exactly 7 units wanted: all of 100 plus 2 of 101.
    auto buy = engine.submit_market(10, Side::Buy, 7);
    REQUIRE(buy.status == OrderStatus::Filled);
    REQUIRE(buy.remaining_quantity == 0);
    REQUIRE(buy.fills.size() == 2);
    REQUIRE(buy.fills[0].price == 100);
    REQUIRE(buy.fills[0].quantity == 5);
    REQUIRE(buy.fills[1].price == 101);
    REQUIRE(buy.fills[1].quantity == 2);

    // 3 units remain at 101; nothing rested on the bid side.
    REQUIRE(engine.book().best_ask() == 101);
    REQUIRE(engine.book().volume_at(Side::Sell, 101) == 3);
    REQUIRE_FALSE(engine.book().best_bid().has_value());
}

TEST_CASE("market order on an empty opposite side is rejected, no mutation",
          "[engine][market]") {
    MatchingEngine engine;
    // Only bids rest; a market BUY has no asks to cross.
    engine.submit_limit(1, Side::Buy, 100, 5);

    auto buy = engine.submit_market(10, Side::Buy, 5);
    REQUIRE(buy.status == OrderStatus::Rejected);
    REQUIRE(buy.fills.empty());
    REQUIRE(buy.remaining_quantity == 5);

    // The book is untouched: the resting bid is exactly as it was, no ask
    // appeared, and the market order id is not on the book.
    REQUIRE(engine.book().best_bid() == 100);
    REQUIRE(engine.book().volume_at(Side::Buy, 100) == 5);
    REQUIRE(engine.book().depth(Side::Buy) == 1);
    REQUIRE_FALSE(engine.book().best_ask().has_value());
    REQUIRE_FALSE(engine.book().contains(10));
}

TEST_CASE("IOC limit partially fills then cancels the remainder (nothing rests)",
          "[engine][ioc]") {
    MatchingEngine engine;
    // Only 4 units available at/under the buyer's limit.
    engine.submit_limit(1, Side::Sell, 100, 4);
    engine.submit_limit(2, Side::Sell, 105, 10);  // above the limit

    // IOC buy for 10 @ 100: takes the 4, cannot reach 105, cancels the rest.
    auto buy = engine.submit_limit(10, Side::Buy, 100, 10, TimeInForce::IOC);
    REQUIRE(buy.status == OrderStatus::PartiallyFilled);
    REQUIRE(buy.fills.size() == 1);
    REQUIRE(buy.fills[0].price == 100);
    REQUIRE(buy.fills[0].quantity == 4);
    REQUIRE(buy.remaining_quantity == 6);

    // Nothing rested: no bid at 100, the IOC id is gone, the 105 ask untouched.
    REQUIRE_FALSE(engine.book().best_bid().has_value());
    REQUIRE_FALSE(engine.book().contains(10));
    REQUIRE(engine.book().best_ask() == 105);
    REQUIRE(engine.book().volume_at(Side::Sell, 105) == 10);
}

TEST_CASE("IOC limit that crosses nothing is cancelled with no fills",
          "[engine][ioc]") {
    MatchingEngine engine;
    engine.submit_limit(1, Side::Sell, 105, 5);  // best ask above the limit

    // IOC buy @ 100 cannot cross the 105 ask: zero fills, cancelled, nothing
    // rests.
    auto buy = engine.submit_limit(10, Side::Buy, 100, 5, TimeInForce::IOC);
    REQUIRE(buy.status == OrderStatus::Cancelled);
    REQUIRE(buy.fills.empty());
    REQUIRE(buy.remaining_quantity == 5);
    REQUIRE_FALSE(engine.book().best_bid().has_value());
    REQUIRE_FALSE(engine.book().contains(10));
}

TEST_CASE("IOC limit that fully crosses reports Filled", "[engine][ioc]") {
    MatchingEngine engine;
    engine.submit_limit(1, Side::Sell, 100, 10);

    auto buy = engine.submit_limit(10, Side::Buy, 100, 10, TimeInForce::IOC);
    REQUIRE(buy.status == OrderStatus::Filled);
    REQUIRE(buy.remaining_quantity == 0);
    REQUIRE(buy.fills.size() == 1);
    REQUIRE_FALSE(engine.book().contains(10));
}

TEST_CASE("FOK that can be fully filled executes completely", "[engine][fok]") {
    MatchingEngine engine;
    // 5 @ 100 and 6 @ 101 = 11 units within a buyer's 101 limit.
    engine.submit_limit(1, Side::Sell, 100, 5);
    engine.submit_limit(2, Side::Sell, 101, 6);

    // FOK buy for 11 @ 101: the whole order can fill, so it executes in full.
    auto buy = engine.submit_limit(10, Side::Buy, 101, 11, TimeInForce::FOK);
    REQUIRE(buy.status == OrderStatus::Filled);
    REQUIRE(buy.remaining_quantity == 0);
    REQUIRE(buy.fills.size() == 2);
    REQUIRE(buy.fills[0].price == 100);
    REQUIRE(buy.fills[0].quantity == 5);
    REQUIRE(buy.fills[1].price == 101);
    REQUIRE(buy.fills[1].quantity == 6);

    // Both ask levels are fully consumed; nothing rested.
    REQUIRE_FALSE(engine.book().best_ask().has_value());
    REQUIRE_FALSE(engine.book().contains(10));
}

TEST_CASE("FOK that cannot fill is rejected with no trades and no mutation",
          "[engine][fok]") {
    MatchingEngine engine;
    // Only 8 units exist within the limit (5 @ 100, 3 @ 101); 4 more sit at 105
    // above the buyer's reach.
    engine.submit_limit(1, Side::Sell, 100, 5);
    engine.submit_limit(2, Side::Sell, 101, 3);
    engine.submit_limit(3, Side::Sell, 105, 4);

    // FOK buy for 10 @ 101 needs 10 but only 8 are crossable: reject outright.
    auto buy = engine.submit_limit(10, Side::Buy, 101, 10, TimeInForce::FOK);
    REQUIRE(buy.status == OrderStatus::Rejected);
    REQUIRE(buy.fills.empty());
    REQUIRE(buy.remaining_quantity == 10);

    // The book is completely untouched.
    REQUIRE(engine.book().best_ask() == 100);
    REQUIRE(engine.book().volume_at(Side::Sell, 100) == 5);
    REQUIRE(engine.book().volume_at(Side::Sell, 101) == 3);
    REQUIRE(engine.book().volume_at(Side::Sell, 105) == 4);
    REQUIRE(engine.book().contains(1));
    REQUIRE(engine.book().contains(2));
    REQUIRE(engine.book().contains(3));
    REQUIRE_FALSE(engine.book().contains(10));
}

namespace {

// A snapshot of every observable facet of the book on both sides: best prices,
// per-side depth, and the aggregate volume resting at each distinct price seen.
// Two equal snapshots mean the book is, observably, byte-for-byte identical.
struct BookSnapshot {
    std::optional<Price> best_bid;
    std::optional<Price> best_ask;
    std::size_t bid_depth = 0;
    std::size_t ask_depth = 0;
    std::vector<std::pair<Price, Quantity>> bid_volumes;
    std::vector<std::pair<Price, Quantity>> ask_volumes;

    bool operator==(const BookSnapshot&) const = default;
};

BookSnapshot snapshot(const OrderBook& book,
                      const std::vector<Price>& bid_prices,
                      const std::vector<Price>& ask_prices) {
    BookSnapshot s;
    s.best_bid = book.best_bid();
    s.best_ask = book.best_ask();
    s.bid_depth = book.depth(Side::Buy);
    s.ask_depth = book.depth(Side::Sell);
    for (Price p : bid_prices) {
        s.bid_volumes.emplace_back(p, book.volume_at(Side::Buy, p));
    }
    for (Price p : ask_prices) {
        s.ask_volumes.emplace_back(p, book.volume_at(Side::Sell, p));
    }
    return s;
}

}  // namespace

TEST_CASE("a rejected FOK leaves the book state byte-for-byte unchanged",
          "[engine][fok]") {
    MatchingEngine engine;
    // Build a two-sided book with multiple levels so a snapshot is meaningful.
    engine.submit_limit(1, Side::Buy, 98, 7);
    engine.submit_limit(2, Side::Buy, 99, 4);
    engine.submit_limit(3, Side::Sell, 100, 5);
    engine.submit_limit(4, Side::Sell, 101, 3);
    engine.submit_limit(5, Side::Sell, 105, 4);

    const std::vector<Price> bids{98, 99};
    const std::vector<Price> asks{100, 101, 105};
    const BookSnapshot before = snapshot(engine.book(), bids, asks);

    // FOK buy that cannot be satisfied (wants 10 @ 101, only 8 crossable).
    auto buy = engine.submit_limit(10, Side::Buy, 101, 10, TimeInForce::FOK);
    REQUIRE(buy.status == OrderStatus::Rejected);
    REQUIRE(buy.fills.empty());

    const BookSnapshot after = snapshot(engine.book(), bids, asks);
    REQUIRE(before == after);
    REQUIRE_FALSE(engine.book().contains(10));
}

// ----------------------------------------------------------------------------
// Cancel and modify. These exercise the O(1) id index: pulling a resting order
// out of the book, shrinking it in place (keeping time priority), and the
// cancel-and-resubmit path that price changes / size increases take (losing it).
// ----------------------------------------------------------------------------

TEST_CASE("cancel removes a resting order; volume, depth and best recompute",
          "[engine][cancel]") {
    MatchingEngine engine;
    engine.submit_limit(1, Side::Buy, 100, 5);  // best bid
    engine.submit_limit(2, Side::Buy, 99, 7);   // second level

    REQUIRE(engine.book().best_bid() == 100);
    REQUIRE(engine.book().depth(Side::Buy) == 2);

    // Cancel the best bid: it's gone, its volume drops to 0, the level vanishes,
    // and the best bid falls to the surviving level.
    REQUIRE(engine.cancel(1));
    REQUIRE_FALSE(engine.book().contains(1));
    REQUIRE(engine.book().volume_at(Side::Buy, 100) == 0);
    REQUIRE(engine.book().depth(Side::Buy) == 1);
    REQUIRE(engine.book().best_bid() == 99);
    REQUIRE(engine.book().volume_at(Side::Buy, 99) == 7);
}

TEST_CASE("cancel works on the remaining qty of a partially-filled order",
          "[engine][cancel]") {
    MatchingEngine engine;
    engine.submit_limit(1, Side::Buy, 100, 10);

    // Cross 4 units; order 1 is partially filled with 6 still resting.
    engine.submit_limit(2, Side::Sell, 100, 4);
    REQUIRE(engine.book().volume_at(Side::Buy, 100) == 6);

    // Cancelling pulls the remaining 6 out cleanly, emptying the book.
    REQUIRE(engine.cancel(1));
    REQUIRE_FALSE(engine.book().contains(1));
    REQUIRE(engine.book().volume_at(Side::Buy, 100) == 0);
    REQUIRE_FALSE(engine.book().best_bid().has_value());
    REQUIRE(engine.book().depth(Side::Buy) == 0);
}

TEST_CASE("modify quantity-down at the same price keeps queue position",
          "[engine][modify]") {
    MatchingEngine engine;
    // Two sells at the same price; order 1 arrived first (time priority).
    engine.submit_limit(1, Side::Sell, 100, 10);
    engine.submit_limit(2, Side::Sell, 100, 10);

    // Shrink the first to 4 at the same price: it stays resting and keeps its
    // spot at the FRONT of the level.
    auto m = engine.modify(1, 100, 4);
    REQUIRE(m.status == OrderStatus::Resting);
    REQUIRE(m.remaining_quantity == 4);
    REQUIRE(m.fills.empty());
    REQUIRE(engine.book().volume_at(Side::Sell, 100) == 14);

    // A buy for 5 must still hit order 1 first (all 4), then 1 unit of order 2 —
    // proving order 1 retained time priority despite the modify.
    auto buy = engine.submit_limit(10, Side::Buy, 100, 5);
    REQUIRE(buy.fills.size() == 2);
    REQUIRE(buy.fills[0].resting_id == 1);
    REQUIRE(buy.fills[0].quantity == 4);
    REQUIRE(buy.fills[1].resting_id == 2);
    REQUIRE(buy.fills[1].quantity == 1);
}

TEST_CASE("modify to a new price loses time priority (moves to the back)",
          "[engine][modify]") {
    MatchingEngine engine;
    engine.submit_limit(1, Side::Sell, 100, 5);  // arrived first, at 100
    engine.submit_limit(2, Side::Sell, 101, 5);  // arrived second, at 101

    // Move order 1 up to 101. There is no crossing bid, so it just re-rests — but
    // at the BACK of the 101 level, behind order 2 which was already there. The
    // 100 level disappears.
    auto m = engine.modify(1, 101, 5);
    REQUIRE(m.status == OrderStatus::Resting);
    REQUIRE(m.fills.empty());
    REQUIRE(engine.book().depth(Side::Sell) == 1);
    REQUIRE(engine.book().volume_at(Side::Sell, 101) == 10);

    // A buy for 5 at 101 now hits order 2 first; order 1 forfeited its priority.
    auto buy = engine.submit_limit(10, Side::Buy, 101, 5);
    REQUIRE(buy.fills.size() == 1);
    REQUIRE(buy.fills[0].resting_id == 2);
    REQUIRE_FALSE(engine.book().contains(2));
    REQUIRE(engine.book().contains(1));
}

TEST_CASE("modify quantity-up at the same price loses time priority",
          "[engine][modify]") {
    MatchingEngine engine;
    engine.submit_limit(1, Side::Sell, 100, 5);  // arrived first
    engine.submit_limit(2, Side::Sell, 100, 5);  // arrived second

    // Grow order 1 from 5 to 8 at the same price: a size INCREASE forfeits
    // priority, so order 1 is re-queued at the back of the 100 level.
    auto m = engine.modify(1, 100, 8);
    REQUIRE(m.status == OrderStatus::Resting);
    REQUIRE(m.fills.empty());
    REQUIRE(engine.book().volume_at(Side::Sell, 100) == 13);

    // A buy for 5 must now hit order 2 (the new front) first.
    auto buy = engine.submit_limit(10, Side::Buy, 100, 5);
    REQUIRE(buy.fills.size() == 1);
    REQUIRE(buy.fills[0].resting_id == 2);
    REQUIRE(buy.fills[0].quantity == 5);
    // Order 1 still rests in full (8) at the back.
    REQUIRE(engine.book().volume_at(Side::Sell, 100) == 8);
    REQUIRE(engine.book().contains(1));
}

TEST_CASE("modify to an aggressive price crosses and trades immediately",
          "[engine][modify]") {
    MatchingEngine engine;
    engine.submit_limit(1, Side::Buy, 100, 5);   // resting bid, seq 1
    engine.submit_limit(2, Side::Sell, 105, 5);  // resting ask, seq 2, not crossing

    // Re-price the ask down to 100: it now crosses the resting bid and fills
    // immediately. It keeps OrderId 2 but is stamped with a NEW sequence (3).
    auto m = engine.modify(2, 100, 5);
    REQUIRE(m.id == 2);
    REQUIRE(m.status == OrderStatus::Filled);
    REQUIRE(m.remaining_quantity == 0);
    REQUIRE(m.fills.size() == 1);
    REQUIRE(m.fills[0].aggressor_id == 2);
    REQUIRE(m.fills[0].resting_id == 1);
    REQUIRE(m.fills[0].price == 100);
    REQUIRE(m.fills[0].quantity == 5);
    REQUIRE(m.fills[0].sequence == 3);  // a fresh sequence, not the original 2

    // Both orders are gone; the book is empty.
    REQUIRE_FALSE(engine.book().contains(1));
    REQUIRE_FALSE(engine.book().contains(2));
    REQUIRE_FALSE(engine.book().best_bid().has_value());
    REQUIRE_FALSE(engine.book().best_ask().has_value());
}

TEST_CASE("cancel and modify on an unknown / non-resting id are graceful",
          "[engine][cancel][modify]") {
    MatchingEngine engine;

    // Never-seen id.
    REQUIRE_FALSE(engine.cancel(999));
    auto m = engine.modify(999, 100, 5);
    REQUIRE(m.id == 999);
    REQUIRE(m.status == OrderStatus::Rejected);
    REQUIRE(m.fills.empty());

    // An id that filled completely is no longer resting, so it can't be
    // cancelled or modified either.
    engine.submit_limit(1, Side::Sell, 100, 5);
    engine.submit_limit(2, Side::Buy, 100, 5);  // fully fills order 1
    REQUIRE_FALSE(engine.book().contains(1));
    REQUIRE_FALSE(engine.cancel(1));
    REQUIRE(engine.modify(1, 100, 3).status == OrderStatus::Rejected);

    // A double-cancel: the second is a no-op false.
    engine.submit_limit(3, Side::Buy, 99, 5);
    REQUIRE(engine.cancel(3));
    REQUIRE_FALSE(engine.cancel(3));
}
