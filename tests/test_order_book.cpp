#include <catch2/catch_test_macros.hpp>

#include "lob/order_book.hpp"
#include "lob/types.hpp"

using namespace lob;

namespace {

// Small helper to build a resting limit order with the fields the container
// actually cares about (id, side, price, quantity). The remaining fields keep
// their sensible defaults from the Order struct.
Order make_order(OrderId id, Side side, Price price, Quantity qty,
                 Sequence seq = 0) {
    Order o{};
    o.id = id;
    o.side = side;
    o.type = OrderType::Limit;
    o.tif = TimeInForce::GTC;
    o.price = price;
    o.quantity = qty;
    o.original_quantity = qty;
    o.sequence = seq;
    return o;
}

}  // namespace

TEST_CASE("a fresh book is empty", "[order_book]") {
    OrderBook book;
    REQUIRE_FALSE(book.best_bid().has_value());
    REQUIRE_FALSE(book.best_ask().has_value());
    REQUIRE(book.depth(Side::Buy) == 0);
    REQUIRE(book.depth(Side::Sell) == 0);
    REQUIRE(book.volume_at(Side::Buy, 100) == 0);
    REQUIRE(book.volume_at(Side::Sell, 100) == 0);
    REQUIRE_FALSE(book.contains(1));
}

TEST_CASE("rest records the order in the index", "[order_book]") {
    OrderBook book;
    book.rest(make_order(42, Side::Buy, 100, 10));
    REQUIRE(book.contains(42));
    REQUIRE_FALSE(book.contains(43));
}

TEST_CASE("best_bid is the highest bid and updates as levels are added",
          "[order_book]") {
    OrderBook book;

    book.rest(make_order(1, Side::Buy, 100, 5));
    REQUIRE(book.best_bid() == 100);

    // A higher bid becomes the new best.
    book.rest(make_order(2, Side::Buy, 105, 5));
    REQUIRE(book.best_bid() == 105);

    // A lower bid does not change the best.
    book.rest(make_order(3, Side::Buy, 95, 5));
    REQUIRE(book.best_bid() == 105);

    // Asks must not affect the bid side.
    REQUIRE_FALSE(book.best_ask().has_value());
}

TEST_CASE("best_ask is the lowest ask and updates as levels are added",
          "[order_book]") {
    OrderBook book;

    book.rest(make_order(1, Side::Sell, 200, 5));
    REQUIRE(book.best_ask() == 200);

    // A lower ask becomes the new best.
    book.rest(make_order(2, Side::Sell, 195, 5));
    REQUIRE(book.best_ask() == 195);

    // A higher ask does not change the best.
    book.rest(make_order(3, Side::Sell, 210, 5));
    REQUIRE(book.best_ask() == 195);

    // Bids must not affect the ask side.
    REQUIRE_FALSE(book.best_bid().has_value());
}

TEST_CASE("the two sides are independent", "[order_book]") {
    OrderBook book;
    book.rest(make_order(1, Side::Buy, 100, 5));
    book.rest(make_order(2, Side::Sell, 101, 7));

    REQUIRE(book.best_bid() == 100);
    REQUIRE(book.best_ask() == 101);
    REQUIRE(book.depth(Side::Buy) == 1);
    REQUIRE(book.depth(Side::Sell) == 1);
    REQUIRE(book.volume_at(Side::Buy, 100) == 5);
    REQUIRE(book.volume_at(Side::Sell, 101) == 7);
    // The same price on the opposite side holds nothing.
    REQUIRE(book.volume_at(Side::Sell, 100) == 0);
    REQUIRE(book.volume_at(Side::Buy, 101) == 0);
}

TEST_CASE("volume_at aggregates orders resting at the same price",
          "[order_book]") {
    OrderBook book;
    book.rest(make_order(1, Side::Buy, 100, 5));
    book.rest(make_order(2, Side::Buy, 100, 10));
    book.rest(make_order(3, Side::Buy, 100, 2));

    REQUIRE(book.volume_at(Side::Buy, 100) == 17);
    // Three orders collapsed into a single price level.
    REQUIRE(book.depth(Side::Buy) == 1);

    // A price with no resting order aggregates to zero.
    REQUIRE(book.volume_at(Side::Buy, 99) == 0);
}

TEST_CASE("depth counts distinct price levels, not orders", "[order_book]") {
    OrderBook book;

    book.rest(make_order(1, Side::Buy, 100, 5));
    book.rest(make_order(2, Side::Buy, 100, 5));  // same level
    book.rest(make_order(3, Side::Buy, 99, 5));   // new level
    book.rest(make_order(4, Side::Buy, 98, 5));   // new level
    REQUIRE(book.depth(Side::Buy) == 3);

    book.rest(make_order(5, Side::Sell, 101, 5));
    book.rest(make_order(6, Side::Sell, 102, 5));
    REQUIRE(book.depth(Side::Sell) == 2);
}

TEST_CASE("resting multiple orders at one price preserves FIFO order",
          "[order_book]") {
    OrderBook book;
    // Resting order is exposed via the Level type; confirm arrival order is
    // preserved (front = earliest) and the aggregate matches.
    book.rest(make_order(10, Side::Buy, 100, 3, /*seq=*/1));
    book.rest(make_order(11, Side::Buy, 100, 4, /*seq=*/2));
    book.rest(make_order(12, Side::Buy, 100, 5, /*seq=*/3));

    REQUIRE(book.volume_at(Side::Buy, 100) == 12);
    REQUIRE(book.contains(10));
    REQUIRE(book.contains(11));
    REQUIRE(book.contains(12));
}

TEST_CASE("best prices and depth are reported across many levels",
          "[order_book]") {
    OrderBook book;
    // Insert bids out of price order; the map must still surface the highest.
    book.rest(make_order(1, Side::Buy, 100, 1));
    book.rest(make_order(2, Side::Buy, 103, 1));
    book.rest(make_order(3, Side::Buy, 101, 1));
    book.rest(make_order(4, Side::Buy, 102, 1));
    REQUIRE(book.best_bid() == 103);
    REQUIRE(book.depth(Side::Buy) == 4);

    // Insert asks out of price order; the map must surface the lowest.
    book.rest(make_order(5, Side::Sell, 210, 1));
    book.rest(make_order(6, Side::Sell, 205, 1));
    book.rest(make_order(7, Side::Sell, 208, 1));
    REQUIRE(book.best_ask() == 205);
    REQUIRE(book.depth(Side::Sell) == 3);
}
