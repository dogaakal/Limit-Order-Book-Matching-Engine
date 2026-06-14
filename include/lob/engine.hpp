#pragma once

#include <optional>
#include <vector>

#include "lob/events.hpp"
#include "lob/order_book.hpp"
#include "lob/types.hpp"

// The MatchingEngine layers price-time-priority matching on top of the passive
// OrderBook container. The book knows how to *store* resting orders and reach
// the best one on each side; the engine knows how to *cross* an incoming order
// against the resting ones, print trades, and rest whatever is left.
//
// ----------------------------------------------------------------------------
// Matching rules (price-time priority)
// ----------------------------------------------------------------------------
//   * An incoming BUY crosses while it still has quantity, an ask exists, and
//     the best ask is <= its limit price. An incoming SELL crosses while it has
//     quantity, a bid exists, and the best bid is >= its limit price.
//   * Each step matches against the FRONT order of the BEST opposite price level
//     — best price first (price priority), and FIFO within a level (time
//     priority), exactly the ordering the OrderBook surfaces via front().
//   * Every match executes at the RESTING (maker) order's price. A crossing
//     aggressor therefore receives any price improvement: it never pays worse
//     than its limit, and trades better when the resting price is better.
//   * Both orders are decremented by the matched quantity. A resting order that
//     reaches zero is removed; the incoming order stops once it reaches zero.
//   * After matching, what happens to any unfilled remainder depends on the
//     order's type and time-in-force (below). The crossing itself is identical
//     in every case and lives in one place: the private match() core.
//
// ----------------------------------------------------------------------------
// Order types and time-in-force
// ----------------------------------------------------------------------------
//   * GTC limit: match, then REST the remainder (Resting if nothing filled,
//     PartiallyFilled if some did, Filled if none is left).
//   * IOC limit: match at/through the limit, then CANCEL the remainder instead
//     of resting (Filled / PartiallyFilled / Cancelled if nothing crossed).
//   * FOK limit: all-or-nothing. A check-then-execute: first ask the book
//     whether enough crossable volume exists to fill the whole order; only if
//     it does do we match (which then fills completely, status Filled). If not,
//     reject with zero trades and — crucially — zero book mutation.
//   * Market: cross against the opposite side until filled or that side is
//     empty, taking any price (no limit). It NEVER rests; any remainder is
//     cancelled. Filled / PartiallyFilled / Rejected when the opposite side was
//     empty so nothing traded at all.
//
// The single matching loop is match(), which takes an optional price bound: a
// concrete Price for limit orders (the crossing predicate uses it) or
// std::nullopt for market orders (no bound — cross at any price). submit_limit
// and submit_market both delegate to it, so the price-time-priority walk is
// written exactly once.
//
// ----------------------------------------------------------------------------
// Order validation and the duplicate-id (self-trade) policy
// ----------------------------------------------------------------------------
// Every submission is validated up front and, if invalid, Rejected with ZERO
// book mutation (no trades, no resting node, no sequence consumed):
//
//   * Quantity must be > 0. (Quantity is unsigned, so "negative" is simply 0.)
//   * A limit order's Price must be > 0; market orders carry no price.
//   * The OrderId must not already be LIVE (resting) on the book.
//
// That last rule is the engine's self-trade / id-reuse policy. While an id is
// resting it uniquely names one live order, so a second submission with the
// same id is rejected outright ("duplicate live order id") rather than allowed
// to overwrite or self-match. An id becomes reusable again the moment its order
// leaves the book (fully filled, cancelled, or an IOC/market remainder
// discarded): cancel-then-resubmit of the same id is therefore allowed, and
// modify keeps an order's id precisely because the order stays live throughout.
//
// We deliberately do NOT implement account/owner-based self-trade prevention
// (cancelling or skipping a resting order because the incoming aggressor shares
// its owner): the Order type carries no owner field, and matching is purely
// price-time. Such a policy is an optional venue feature and, if added later,
// would live behind a flag with the owner attached to Order — it is out of
// scope here and the duplicate-live-id rule above is the only id-level
// protection the engine makes.

namespace lob {

class MatchingEngine {
public:
    // Construct an engine with an optional event sink (default: none). The sink
    // is borrowed, not owned: the caller must keep it alive for the engine's
    // lifetime. With no sink attached the engine does zero per-event work on the
    // hot path (a single null-pointer check gates all emission). See events.hpp
    // for the emission contract.
    explicit MatchingEngine(EventSink* sink = nullptr) : sink_(sink) {}

    // Attach (or, with nullptr, detach) the event sink. The previous sink, if
    // any, is no longer notified.
    void set_event_sink(EventSink* sink) { sink_ = sink; }

    // Submit a limit order. It is stamped with the next arrival Sequence, then
    // matched against the opposite side per the rules above. The remainder is
    // rested (GTC), cancelled (IOC), or the whole order is rejected up front
    // (FOK) when it cannot fill in full. Returns the generated trades, the
    // still-unfilled quantity, and the resulting status.
    OrderResult submit_limit(OrderId id, Side side, Price price, Quantity qty,
                             TimeInForce tif = TimeInForce::GTC);

    // Submit a market order: cross against the opposite side at any price until
    // filled or that side is empty. A market order never rests; any unfilled
    // remainder is cancelled. Status is Filled, PartiallyFilled, or Rejected
    // (when the opposite side was empty and nothing traded).
    OrderResult submit_market(OrderId id, Side side, Quantity qty);

    // Cancel a resting order by id. Removes it from the book in O(1) via the id
    // index (detaches its node, fixes the level aggregate, drops the level if it
    // empties, erases the index entry). Returns true if an order was cancelled,
    // or false if the id isn't resting — i.e. it was never accepted, already
    // fully filled, or already cancelled. There is nothing to undo in that case.
    bool cancel(OrderId id);

    // Modify a resting order, following real venue priority rules:
    //
    //   * A pure quantity DECREASE at the SAME price keeps the order's place in
    //     the FIFO queue (it retains time priority): we just lower the resting
    //     size in place. Shrinking your own order disadvantages no one queued
    //     behind you, so venues let you keep your spot.
    //   * ANY price change, OR a quantity INCREASE, FORFEITS time priority. It is
    //     implemented as cancel + re-submit as a fresh aggressor at the back of
    //     the (possibly new) price level: it keeps the same OrderId but gets a
    //     NEW arrival sequence, and — because it re-enters the matching path — it
    //     may cross and trade immediately if the new price is aggressive.
    //     Improving your price or growing your size would let you jump the queue
    //     on your old timestamp, which would be unfair, so it counts as new.
    //   * An unknown / non-resting id is Rejected (no trades, no book change).
    //
    // The returned OrderResult mirrors submit_limit: any trades generated, the
    // still-unfilled quantity, and the resulting status.
    OrderResult modify(OrderId id, Price new_price, Quantity new_qty);

    // Read-only access to the underlying book (best prices, depth, volume).
    const OrderBook& book() const { return book_; }

private:
    // The shared matching core for both limit and market orders. Crosses an
    // aggressor of `qty` units on `side` against the opposite side in
    // price-then-time order, appending a Trade for each execution to `fills`
    // (each stamped with `id`/`seq`), and returns the quantity still unfilled.
    // `bound` is the aggressor's limit price, or std::nullopt for a market order
    // (which crosses at any price). This function only matches and mutates
    // resting orders; it never rests the aggressor — callers decide what to do
    // with the remainder.
    Quantity match(OrderId id, Side side, Quantity qty,
                   std::optional<Price> bound, Sequence seq,
                   std::vector<Trade>& fills);

    // The matching + resting core of submit_limit, WITHOUT any event emission.
    // The public submit_limit wraps this and emits; modify's cancel-and-resubmit
    // slow path calls it directly so the re-entry surfaces as a single
    // on_order_modified rather than a fresh accept/trade stream.
    OrderResult submit_limit_core(OrderId id, Side side, Price price,
                                  Quantity qty, TimeInForce tif);

    OrderBook book_;
    // Optional, borrowed event sink. nullptr means "no observer": all emission
    // is gated behind a single null check, so an unattached engine pays nothing.
    EventSink* sink_ = nullptr;
    // Next arrival stamp; starts at 1 so a sequence of 0 unambiguously means
    // "never assigned". Monotonic and engine-controlled, so time priority can't
    // be gamed by clients.
    Sequence next_sequence_ = 1;
};

}  // namespace lob
