#pragma once

#include <cstdint>
#include <vector>

#include "lob/feed.hpp"
#include "lob/types.hpp"

// A synthetic order-flow generator for benchmarking and demos. It produces a
// realistic-ish mix of events around a moving mid price and is fully
// DETERMINISTIC: the same GenConfig (in particular the same seed) always yields
// the same feed, so a benchmark or test can pin an exact trade count.
//
// What "realistic-ish" means here:
//   * a mid price that random-walks over the run, with a configurable spread;
//   * mostly passive limit orders resting near the mid, a few priced to cross
//     (marketable), plus genuine market orders, so the book actually trades;
//   * cancels and modifies that target previously-issued resting ids, so the
//     book churns the way a live one does rather than only growing.
//
// It does NOT simulate the matching engine while generating, so a cancel/modify
// may target an id that has since fully filled; that surfaces as a harmless
// no-op on replay (see replay.hpp). The generator only tracks ids it issued as
// resting GTC limits, so the large majority of cancels/modifies do hit live
// orders.

namespace lob {

// Knobs for the generator. Defaults produce a ~100k-event feed clustered around
// a mid of 10000 ticks with a small spread and a healthy churn of trades.
struct GenConfig {
    std::uint64_t num_events  = 100'000;  // total feed rows to emit
    std::uint64_t seed        = 1;        // RNG seed; same seed => same feed

    Price initial_mid = 10'000;  // starting mid price in ticks
    Price spread      = 4;       // resting bid/ask gap around the mid (ticks)
    Price depth       = 12;      // how far past the spread passive orders sit
    Price mid_vol     = 2;       // max per-step random-walk move of the mid
    Price min_price   = 1;       // hard floor; prices never go below this

    Quantity min_qty = 1;    // smallest order size
    Quantity max_qty = 100;  // largest order size

    // Event-mix probabilities. cancel_frac + modify_frac is the chance an event
    // churns an existing resting id (when any exist); the remainder are New
    // orders. Within a New order, market_frac are market orders and, of the
    // limits, marketable_frac are priced through the spread to trade now.
    double cancel_frac     = 0.22;
    double modify_frac     = 0.06;
    double market_frac     = 0.07;
    double marketable_frac = 0.14;
    double ioc_frac        = 0.04;  // share of passive limits sent IOC
    double fok_frac        = 0.02;  // share of passive limits sent FOK
};

// Generate a feed per `cfg`. The returned events have strictly increasing seq
// starting at 1 and order ids unique across the whole run (ids are never
// reused), so they can be fed straight to the engine via replay().
std::vector<FeedEvent> generate_feed(const GenConfig& cfg);

}  // namespace lob
