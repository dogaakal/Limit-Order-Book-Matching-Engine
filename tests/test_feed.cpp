#include <catch2/catch_test_macros.hpp>

#include <sstream>
#include <string>
#include <vector>

#include "lob/engine.hpp"
#include "lob/events.hpp"
#include "lob/feed.hpp"
#include "lob/generator.hpp"
#include "lob/replay.hpp"
#include "lob/types.hpp"

using namespace lob;

// ----------------------------------------------------------------------------
// These tests cover the market-data layer end to end: that a single CSV line
// decodes to the right FeedEvent, that serialize -> parse is a faithful
// round-trip, and — the headline test the task asks for — that a generated feed
// run through parser -> replay produces a SANE, DETERMINISTIC trade count for a
// fixed seed.
// ----------------------------------------------------------------------------

TEST_CASE("a single feed line decodes to the expected event", "[feed]") {
    FeedEvent ev;
    REQUIRE(parse_feed_line("42,N,7,B,L,10000,5,G", ev));
    REQUIRE(ev.seq == 42);
    REQUIRE(ev.action == FeedAction::New);
    REQUIRE(ev.order_id == 7);
    REQUIRE(ev.side == Side::Buy);
    REQUIRE(ev.type == OrderType::Limit);
    REQUIRE(ev.price == 10000);
    REQUIRE(ev.qty == 5);
    REQUIRE(ev.tif == TimeInForce::GTC);
}

TEST_CASE("malformed lines are rejected", "[feed]") {
    FeedEvent ev;
    REQUIRE_FALSE(parse_feed_line("", ev));                      // empty
    REQUIRE_FALSE(parse_feed_line("1,N,7,B,L,100,5", ev));       // too few fields
    REQUIRE_FALSE(parse_feed_line("1,N,7,B,L,100,5,G,X", ev));   // too many fields
    REQUIRE_FALSE(parse_feed_line("1,X,7,B,L,100,5,G", ev));     // bad action
    REQUIRE_FALSE(parse_feed_line("1,N,7,Z,L,100,5,G", ev));     // bad side
    REQUIRE_FALSE(parse_feed_line("1,N,7,B,L,1x0,5,G", ev));     // bad price digit
    REQUIRE_FALSE(parse_feed_line("x,N,7,B,L,100,5,G", ev));     // bad seq
}

TEST_CASE("CRLF line endings are tolerated", "[feed]") {
    FeedEvent ev;
    REQUIRE(parse_feed_line("1,C,9,B,L,0,0,G\r", ev));
    REQUIRE(ev.action == FeedAction::Cancel);
    REQUIRE(ev.order_id == 9);
}

TEST_CASE("to_csv / parse_feed_line round-trips every action and field", "[feed]") {
    const std::vector<FeedEvent> samples = {
        {1, FeedAction::New, 10, Side::Buy, OrderType::Limit, 10005, 7, TimeInForce::GTC},
        {2, FeedAction::New, 11, Side::Sell, OrderType::Market, 0, 3, TimeInForce::GTC},
        {3, FeedAction::New, 12, Side::Sell, OrderType::Limit, 9995, 4, TimeInForce::IOC},
        {4, FeedAction::New, 13, Side::Buy, OrderType::Limit, 9990, 9, TimeInForce::FOK},
        {5, FeedAction::Cancel, 10, Side::Buy, OrderType::Limit, 0, 0, TimeInForce::GTC},
        {6, FeedAction::Modify, 13, Side::Buy, OrderType::Limit, 9985, 6, TimeInForce::GTC},
        {7, FeedAction::New, 14, Side::Buy, OrderType::Limit, -5, 1, TimeInForce::GTC},
    };
    for (const FeedEvent& ev : samples) {
        FeedEvent decoded;
        REQUIRE(parse_feed_line(to_csv(ev), decoded));
        REQUIRE(decoded == ev);
    }
}

TEST_CASE("parse_feed skips the header and blank lines", "[feed]") {
    const std::string text =
        "#seq,action,order_id,side,type,price,qty,tif\n"
        "1,N,1,B,L,100,5,G\n"
        "\n"
        "2,N,2,S,L,101,5,G\n";
    const std::vector<FeedEvent> events = parse_feed(text);
    REQUIRE(events.size() == 2);
    REQUIRE(events[0].order_id == 1);
    REQUIRE(events[1].order_id == 2);
}

TEST_CASE("write_feed output parses back to the original events", "[feed]") {
    GenConfig cfg;
    cfg.num_events = 5000;
    cfg.seed = 123;
    const std::vector<FeedEvent> generated = generate_feed(cfg);

    std::ostringstream oss;
    write_feed(generated, oss);
    const std::vector<FeedEvent> reparsed = parse_feed(oss.str());

    REQUIRE(reparsed == generated);
}

TEST_CASE("a generated feed round-trips through parser -> replay deterministically",
          "[feed][replay]") {
    GenConfig cfg;
    cfg.num_events = 20'000;
    cfg.seed = 7;

    // Serialize the generated feed to CSV and parse it back, exercising the same
    // path the CLI/benchmark take (generate -> write -> parse -> replay).
    const std::vector<FeedEvent> generated = generate_feed(cfg);
    std::ostringstream oss;
    write_feed(generated, oss);
    const std::vector<FeedEvent> events = parse_feed(oss.str());
    REQUIRE(events.size() == cfg.num_events);

    auto run = [&]() {
        NullSink sink;
        MatchingEngine engine(&sink);
        return replay(events, engine);
    };

    const ReplayStats a = run();

    // It ran every event and produced a sane, non-trivial amount of trading.
    REQUIRE(a.events_processed == cfg.num_events);
    REQUIRE(a.trades > 0);
    REQUIRE(a.total_volume >= a.trades);  // every trade moves at least one unit

    // Replaying the identical feed yields identical results: the whole pipeline
    // is deterministic for a fixed seed.
    const ReplayStats b = run();
    REQUIRE(b.events_processed == a.events_processed);
    REQUIRE(b.trades == a.trades);
    REQUIRE(b.total_volume == a.total_volume);
    REQUIRE(b.best_bid == a.best_bid);
    REQUIRE(b.best_ask == a.best_ask);
}

TEST_CASE("a different seed produces a different feed", "[feed]") {
    GenConfig a;
    a.num_events = 2000;
    a.seed = 1;
    GenConfig b = a;
    b.seed = 2;
    REQUIRE_FALSE(generate_feed(a) == generate_feed(b));
}
