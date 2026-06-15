#pragma once

#include <cstdint>
#include <iosfwd>
#include <string>
#include <string_view>
#include <vector>

#include "lob/types.hpp"

// The market-data feed layer: a compact CSV wire format plus a fast parser that
// loads a whole file into memory up front, so replay (see replay.hpp) does ZERO
// file I/O in the timed loop. See data/FORMAT.md for the on-disk format spec.
//
// ----------------------------------------------------------------------------
// One line per event:  seq,action,order_id,side,type,price,qty,tif
// ----------------------------------------------------------------------------
//   seq       monotonically increasing arrival index (unsigned)
//   action    N(ew) | C(ancel) | M(odify)
//   order_id  client order id (unsigned)
//   side      B(uy) | S(ell)
//   type      L(imit) | M(arket)
//   price     integer price in ticks (0 for market orders / unused fields)
//   qty       order size (unsigned)
//   tif       G(TC) | I(OC) | F(OK)
//
// Every row carries all eight fields so a parser never has to branch on the
// action to know the column count. For Cancel rows the side/type/price/qty/tif
// columns are placeholders (B,L,0,0,G) — only order_id is consumed. For Modify
// rows price and qty carry the new target values; side/type/tif are placeholders
// (the engine's modify keeps the resting order's side). Which columns matter per
// action is the replay driver's concern; the parser just decodes all eight.

namespace lob {

// What an event asks the engine to do.
enum class FeedAction : std::uint8_t {
    New,     // submit a new limit or market order
    Cancel,  // cancel a resting order by id
    Modify,  // re-price / re-size a resting order by id
};

// One decoded feed record: the in-memory form the parser produces and replay
// consumes. Field-wise equality lets tests round-trip a feed through
// serialize -> parse and assert it is unchanged.
struct FeedEvent {
    Sequence    seq      = 0;
    FeedAction  action   = FeedAction::New;
    OrderId     order_id = 0;
    Side        side     = Side::Buy;
    OrderType   type     = OrderType::Limit;
    Price       price    = 0;
    Quantity    qty      = 0;
    TimeInForce tif      = TimeInForce::GTC;

    bool operator==(const FeedEvent&) const = default;
};

// Parse a single CSV line into `out`, returning true on success and false on any
// malformed field or wrong column count. A trailing '\r' (CRLF files) is
// tolerated. The line must NOT contain the terminating '\n'. This is the
// hand-rolled hot-path decoder: it splits on commas and parses integers
// directly, never touching std::stringstream.
bool parse_feed_line(std::string_view line, FeedEvent& out);

// Parse an entire in-memory CSV buffer into a vector of events. Blank lines and
// lines whose first character is '#' (comments / the optional header) are
// skipped. Throws std::runtime_error naming the 1-based line number on the first
// malformed row.
std::vector<FeedEvent> parse_feed(std::string_view text);

// Read a CSV feed file fully into memory and parse it in one shot, so no file
// I/O happens during replay. Throws std::runtime_error if the file cannot be
// opened or contains a malformed row.
std::vector<FeedEvent> load_feed_file(const std::string& path);

// Serialize one event to its CSV line form (no trailing newline). The inverse of
// parse_feed_line for any event parse_feed_line accepts.
std::string to_csv(const FeedEvent& ev);

// Write a whole feed as CSV to `out`, preceded by a single `#` header line
// naming the columns. Buffered internally so writing millions of rows stays
// cheap; the header line is skipped by parse_feed on the way back in.
void write_feed(const std::vector<FeedEvent>& events, std::ostream& out);

}  // namespace lob
