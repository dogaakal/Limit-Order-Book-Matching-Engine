#pragma once

#include <cstddef>
#include <functional>
#include <list>
#include <map>
#include <optional>
#include <unordered_map>

#include "lob/types.hpp"

// The OrderBook is the resting-order container at the heart of the matching
// engine. This version *stores* orders correctly but does NOT match them: an
// order handed to rest() is assumed to be fully unmatched and is simply placed
// onto its side of the book. Matching is layered on top later; keeping the
// container free of matching logic lets us verify the data structure — FIFO at
// a price, best-price lookup, volume aggregation, depth — in isolation.
//
// ----------------------------------------------------------------------------
// Data structure
// ----------------------------------------------------------------------------
// Each side of the book is a sorted map from Price to a Level. A Level is a
// FIFO queue (std::list<Order>) of the orders resting at that price plus a
// running aggregate quantity, so volume_at() is O(1) and we never rescan the
// queue.
//
//   * Bids are ordered with std::greater<Price>, so begin() is the BEST (the
//     highest) bid.
//   * Asks are ordered with std::less<Price>, so begin() is the BEST (the
//     lowest) ask.
//
// A separate index maps each resting OrderId to a Locator that records the
// order's side, price and the exact std::list iterator of its node. std::list
// nodes are stable — they are not invalidated by insertions or by erasing
// *other* nodes — so the stored iterator remains valid for the lifetime of the
// resting order. That gives future cancel/modify operations O(1) access to any
// order without scanning a price level.

namespace lob {

class OrderBook {
public:
    // A price level: the FIFO queue of orders resting at one price together
    // with their aggregate (summed) remaining quantity.
    struct Level {
        std::list<Order> orders;     // front() = earliest arrival (time priority)
        Quantity total_qty = 0;      // sum of orders[*].quantity, kept in sync
    };

    // Insert a fully-unmatched order onto its side of the book. The order is
    // appended to the back of its price level (preserving time priority) and
    // recorded in the index. The order's id must not already be resting.
    void rest(const Order& order);

    // The highest-priority resting order on `side`: the front (earliest arrival)
    // order of the best price level — best bid for Buy, best ask for Sell — or
    // nullptr when the side is empty. This is the order an incoming aggressor on
    // the opposite side matches against first. The pointer is valid until the
    // next mutation of that side (the underlying std::list node is stable, so it
    // survives changes to *other* nodes, but a fill that empties it invalidates
    // it).
    const Order* front(Side side) const;

    // Apply a fill of `qty` units against the front resting order of `side`
    // (the one returned by front(side)). Decrements that order's remaining
    // quantity and the level aggregate. If the order is exhausted (reaches 0)
    // it is removed from its level and from the id index, and the level itself
    // is popped once it becomes empty — so the book never retains a zero-qty
    // order or an empty level. `qty` must be > 0 and <= the front order's
    // remaining quantity, and `side` must be non-empty.
    void fill_front(Side side, Quantity qty);

    // O(1) lookup of a resting order by id, returning a pointer to its node or
    // nullptr if the id is not currently resting. The pointer is valid until the
    // next mutation that touches this order's node (fill/cancel/reduce). Callers
    // that go on to mutate the book must copy out any fields they need first.
    const Order* get(OrderId id) const;

    // Remove a resting order entirely, in O(1) via the id index: detach its node
    // from the level's FIFO list, subtract its remaining quantity from the level
    // aggregate, drop the level if it becomes empty, and erase the index entry.
    // Returns false (and changes nothing) if the id is not resting.
    bool cancel(OrderId id);

    // Lower a resting order's remaining quantity to new_qty IN PLACE, keeping its
    // exact position in the FIFO queue (and therefore its time priority), and
    // adjust the level aggregate accordingly. new_qty must be > 0 and <= the
    // order's current remaining quantity — this is the shrink-only fast path; a
    // size increase must go through cancel + re-submit so it loses priority.
    // Returns false (and changes nothing) if the id is not resting.
    bool reduce(OrderId id, Quantity new_qty);

    // Best (most aggressive) prices currently resting, or std::nullopt when the
    // corresponding side is empty. Best bid = highest bid; best ask = lowest ask.
    std::optional<Price> best_bid() const;
    std::optional<Price> best_ask() const;

    // Aggregate remaining quantity resting at a given price on a given side.
    // Returns 0 when no order rests there.
    Quantity volume_at(Side side, Price price) const;

    // Total resting quantity on `side` that an aggressor could cross against
    // given its `limit` price — i.e. the sum of total_qty over every price level
    // that satisfies the limit. For the ASK side (an incoming buyer) that means
    // levels priced <= limit; for the BID side (an incoming seller) levels
    // priced >= limit. Because each side is stored best-price-first, the walk
    // can stop at the first non-crossing level. Read-only: the book is not
    // mutated. This is what a fill-or-kill check uses to decide, before touching
    // anything, whether the whole order can be satisfied.
    Quantity crossable_quantity(Side side, Price limit) const;

    // True if an order with this id is currently resting on the book.
    bool contains(OrderId id) const;

    // Number of distinct (non-empty) price levels on a side.
    std::size_t depth(Side side) const;

    // Debug-only structural invariant audit. Returns true if every internal
    // consistency property of the book holds:
    //
    //   * each level's total_qty equals the summed remaining quantity of the
    //     orders resting in it (the aggregate is never out of sync);
    //   * no resting order has zero quantity and no level is empty (drained
    //     orders/levels are always retired);
    //   * the book is never crossed at rest: best_bid < best_ask when both
    //     sides are populated;
    //   * the id index is a bijection with the resting orders — its size equals
    //     the number of resting nodes, and every entry points (by side, price
    //     and exact node address) at an order actually present in a level.
    //
    // This is intended for tests and Debug assertions, NOT the hot path. In a
    // release build (NDEBUG defined) the body is compiled out to an
    // unconditional `return true;`, so it costs nothing and is never relied on
    // in production; the function symbol remains so test code links in any
    // configuration. Run the suite in Debug to actually exercise the checks.
    bool check_invariants() const;

private:
    // Where a resting order lives: which side, which price level, and the exact
    // list node, so it can be reached in O(1) for cancel/modify later.
    struct Locator {
        Side side = Side::Buy;
        Price price = 0;
        std::list<Order>::iterator it;
    };

    // begin() is the best bid (highest price).
    std::map<Price, Level, std::greater<Price>> bids_;
    // begin() is the best ask (lowest price).
    std::map<Price, Level, std::less<Price>> asks_;

    // O(1) lookup from id to the resting order's location.
    std::unordered_map<OrderId, Locator> index_;
};

}  // namespace lob
