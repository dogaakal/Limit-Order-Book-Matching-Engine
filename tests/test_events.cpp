#include <catch2/catch_test_macros.hpp>

#include <vector>

#include "lob/engine.hpp"
#include "lob/events.hpp"
#include "lob/types.hpp"

using namespace lob;

// ----------------------------------------------------------------------------
// These tests pin down the event-emission contract (events.hpp): for a given
// sequence of submits/cancels/modifies, the RecordingSink must capture the exact
// event stream — every event, in order, with the right payload. Each case builds
// the expected stream with the Event factories and compares it whole, so a wrong
// order, a missing event, or a spurious one all fail loudly.
// ----------------------------------------------------------------------------

namespace {

// Convenience: build the Trade an aggressor/resting pair prints, so expected
// streams read like the matching they describe.
Trade trade(OrderId aggressor, OrderId resting, Price price, Quantity qty,
            Sequence seq) {
    Trade t;
    t.aggressor_id = aggressor;
    t.resting_id = resting;
    t.price = price;
    t.quantity = qty;
    t.sequence = seq;
    return t;
}

}  // namespace

TEST_CASE("a resting limit emits only on_order_accepted", "[events]") {
    RecordingSink sink;
    MatchingEngine engine(&sink);

    engine.submit_limit(1, Side::Buy, 100, 10);

    const std::vector<Event> expected{
        Event::accepted(1, Side::Buy, 100, 10),
    };
    REQUIRE(sink.events() == expected);
}

TEST_CASE("a crossing limit emits accept then one trade per fill", "[events]") {
    RecordingSink sink;
    MatchingEngine engine(&sink);

    engine.submit_limit(1, Side::Sell, 100, 5);  // seq 1, rests
    engine.submit_limit(2, Side::Sell, 100, 5);  // seq 2, rests
    engine.submit_limit(3, Side::Buy, 100, 8);   // seq 3, sweeps both partially

    const std::vector<Event> expected{
        Event::accepted(1, Side::Sell, 100, 5),
        Event::accepted(2, Side::Sell, 100, 5),
        Event::accepted(3, Side::Buy, 100, 8),
        Event::make_trade(trade(3, 1, 100, 5, 3)),
        Event::make_trade(trade(3, 2, 100, 3, 3)),
    };
    REQUIRE(sink.events() == expected);
}

TEST_CASE("IOC with an unfilled remainder emits accept, trade, then cancel",
          "[events]") {
    RecordingSink sink;
    MatchingEngine engine(&sink);

    engine.submit_limit(1, Side::Sell, 100, 4);  // seq 1, only 4 crossable
    sink.clear();                                 // focus on the IOC's events

    engine.submit_limit(10, Side::Buy, 100, 10, TimeInForce::IOC);  // seq 2

    const std::vector<Event> expected{
        Event::accepted(10, Side::Buy, 100, 10),
        Event::make_trade(trade(10, 1, 100, 4, 2)),
        Event::cancelled(10),  // the 6 it could not fill is cancelled
    };
    REQUIRE(sink.events() == expected);
}

TEST_CASE("IOC that crosses nothing emits accept then cancel", "[events]") {
    RecordingSink sink;
    MatchingEngine engine(&sink);

    engine.submit_limit(1, Side::Sell, 105, 5);
    sink.clear();

    engine.submit_limit(10, Side::Buy, 100, 5, TimeInForce::IOC);

    const std::vector<Event> expected{
        Event::accepted(10, Side::Buy, 100, 5),
        Event::cancelled(10),
    };
    REQUIRE(sink.events() == expected);
}

TEST_CASE("a fully-filled IOC emits no cancel", "[events]") {
    RecordingSink sink;
    MatchingEngine engine(&sink);

    engine.submit_limit(1, Side::Sell, 100, 5);
    sink.clear();

    engine.submit_limit(10, Side::Buy, 100, 5, TimeInForce::IOC);  // seq 2

    const std::vector<Event> expected{
        Event::accepted(10, Side::Buy, 100, 5),
        Event::make_trade(trade(10, 1, 100, 5, 2)),
    };
    REQUIRE(sink.events() == expected);
}

TEST_CASE("an FOK that cannot fill emits only on_order_rejected", "[events]") {
    RecordingSink sink;
    MatchingEngine engine(&sink);

    engine.submit_limit(1, Side::Sell, 100, 5);  // only 5 crossable
    sink.clear();

    engine.submit_limit(10, Side::Buy, 100, 10, TimeInForce::FOK);

    REQUIRE(sink.events().size() == 1);
    const Event& e = sink.events().front();
    REQUIRE(e.type == EventType::OrderRejected);
    REQUIRE(e.id == 10);
    REQUIRE_FALSE(e.reason.empty());
}

TEST_CASE("an FOK that fills emits accept then its trades", "[events]") {
    RecordingSink sink;
    MatchingEngine engine(&sink);

    engine.submit_limit(1, Side::Sell, 100, 5);
    engine.submit_limit(2, Side::Sell, 101, 6);
    sink.clear();

    engine.submit_limit(10, Side::Buy, 101, 11, TimeInForce::FOK);  // seq 3

    const std::vector<Event> expected{
        Event::accepted(10, Side::Buy, 101, 11),
        Event::make_trade(trade(10, 1, 100, 5, 3)),
        Event::make_trade(trade(10, 2, 101, 6, 3)),
    };
    REQUIRE(sink.events() == expected);
}

TEST_CASE("a market order accepts at price 0, trades, then cancels remainder",
          "[events]") {
    RecordingSink sink;
    MatchingEngine engine(&sink);

    engine.submit_limit(1, Side::Sell, 100, 5);
    engine.submit_limit(2, Side::Sell, 101, 5);
    sink.clear();

    engine.submit_market(10, Side::Buy, 12);  // seq 3, only 10 available

    const std::vector<Event> expected{
        Event::accepted(10, Side::Buy, /*price=*/0, 12),
        Event::make_trade(trade(10, 1, 100, 5, 3)),
        Event::make_trade(trade(10, 2, 101, 5, 3)),
        Event::cancelled(10),  // 2 units the book could not satisfy
    };
    REQUIRE(sink.events() == expected);
}

TEST_CASE("a market order into an empty side emits only on_order_rejected",
          "[events]") {
    RecordingSink sink;
    MatchingEngine engine(&sink);

    engine.submit_limit(1, Side::Buy, 100, 5);  // no asks to cross
    sink.clear();

    engine.submit_market(10, Side::Buy, 5);

    REQUIRE(sink.events().size() == 1);
    REQUIRE(sink.events().front().type == EventType::OrderRejected);
    REQUIRE(sink.events().front().id == 10);
}

TEST_CASE("cancel emits on_order_cancelled only when it removes an order",
          "[events]") {
    RecordingSink sink;
    MatchingEngine engine(&sink);

    engine.submit_limit(1, Side::Buy, 100, 5);
    sink.clear();

    REQUIRE(engine.cancel(1));    // removes order 1
    REQUIRE_FALSE(engine.cancel(1));  // no-op: already gone
    REQUIRE_FALSE(engine.cancel(999));  // no-op: never existed

    const std::vector<Event> expected{
        Event::cancelled(1),
    };
    REQUIRE(sink.events() == expected);
}

TEST_CASE("modify quantity-down emits a single on_order_modified", "[events]") {
    RecordingSink sink;
    MatchingEngine engine(&sink);

    engine.submit_limit(1, Side::Sell, 100, 10);
    sink.clear();

    engine.modify(1, 100, 4);  // in-place shrink, keeps priority

    const std::vector<Event> expected{
        Event::modified(1, 100, 4),
    };
    REQUIRE(sink.events() == expected);
}

TEST_CASE("modify to a new resting price emits one on_order_modified, no trades",
          "[events]") {
    RecordingSink sink;
    MatchingEngine engine(&sink);

    engine.submit_limit(1, Side::Sell, 100, 5);
    engine.submit_limit(2, Side::Sell, 101, 5);
    sink.clear();

    engine.modify(1, 101, 5);  // re-price up; re-rests at the back, no cross

    // The internal cancel + resubmit must NOT surface — only the modify does.
    const std::vector<Event> expected{
        Event::modified(1, 101, 5),
    };
    REQUIRE(sink.events() == expected);
}

TEST_CASE("modify to an aggressive price emits on_order_modified then the trade",
          "[events]") {
    RecordingSink sink;
    MatchingEngine engine(&sink);

    engine.submit_limit(1, Side::Buy, 100, 5);   // seq 1, resting bid
    engine.submit_limit(2, Side::Sell, 105, 5);  // seq 2, not crossing
    sink.clear();

    engine.modify(2, 100, 5);  // re-price down; crosses, new seq is 3

    const std::vector<Event> expected{
        Event::modified(2, 100, 5),
        Event::make_trade(trade(2, 1, 100, 5, 3)),
    };
    REQUIRE(sink.events() == expected);
}

TEST_CASE("modify on an unknown id emits only on_order_rejected", "[events]") {
    RecordingSink sink;
    MatchingEngine engine(&sink);

    engine.modify(999, 100, 5);

    REQUIRE(sink.events().size() == 1);
    REQUIRE(sink.events().front().type == EventType::OrderRejected);
    REQUIRE(sink.events().front().id == 999);
}

TEST_CASE("a mixed session records the full interleaved stream in order",
          "[events]") {
    RecordingSink sink;
    MatchingEngine engine(&sink);

    engine.submit_limit(1, Side::Buy, 100, 10);   // seq 1, rests
    engine.submit_limit(2, Side::Sell, 101, 5);   // seq 2, rests
    engine.submit_limit(3, Side::Sell, 100, 4);   // seq 3, crosses bid 1
    engine.cancel(2);                             // remove the resting ask
    engine.modify(1, 100, 3);                    // shrink remaining bid in place

    const std::vector<Event> expected{
        Event::accepted(1, Side::Buy, 100, 10),
        Event::accepted(2, Side::Sell, 101, 5),
        Event::accepted(3, Side::Sell, 100, 4),
        Event::make_trade(trade(3, 1, 100, 4, 3)),
        Event::cancelled(2),
        Event::modified(1, 100, 3),
    };
    REQUIRE(sink.events() == expected);
}

TEST_CASE("no sink attached is a safe no-op; drain empties the recorder",
          "[events]") {
    // With no sink the engine must behave identically and simply emit nothing.
    MatchingEngine engine;
    auto res = engine.submit_limit(1, Side::Buy, 100, 5);
    REQUIRE(res.status == OrderStatus::Resting);

    // drain() moves the buffer out and leaves the sink empty.
    RecordingSink sink;
    sink.on_order_cancelled(7);
    REQUIRE(sink.events().size() == 1);
    std::vector<Event> drained = sink.drain();
    REQUIRE(drained.size() == 1);
    REQUIRE(drained.front() == Event::cancelled(7));
    REQUIRE(sink.events().empty());
}
