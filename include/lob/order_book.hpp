#pragma once

#include <cstddef>
#include <deque>
#include <map>
#include <optional>
#include <vector>

#include "lob/flat_id_map.hpp"
#include "lob/types.hpp"

// The OrderBook is the resting-order container at the heart of the matching
// engine. This version *stores* orders correctly but does NOT match them: an
// order handed to rest() is assumed to be fully unmatched and is simply placed
// onto its side of the book. Matching is layered on top later; keeping the
// container free of matching logic lets us verify the data structure — FIFO at
// a price, best-price lookup, volume aggregation, depth — in isolation.
//
// ----------------------------------------------------------------------------
// Data structure: the price LADDER
// ----------------------------------------------------------------------------
// Each side of the book is a price-indexed FLAT ARRAY ("ladder"): a contiguous
// std::vector<Level> in which a price maps to a slot in O(1) by simple
// subtraction, `index = price - base`. Compared with the std::map it replaces
// (O(log n) per access, a heap-allocated red-black tree node per price level,
// and pointer-chasing across cache lines), the ladder is:
//
//   * O(1) — direct indexing, no comparisons, no tree descent;
//   * cache-local — the active levels around the touched price sit in adjacent
//     slots on a handful of cache lines, and real order flow clusters tightly
//     around the mid, so the working set stays hot;
//   * allocation-free per level — a price level is just a slot that already
//     exists; creating/destroying a level never touches the allocator.
//
// The trade-off is a bounded, pre-sized price band: the array spans
// [base, base + kCapacity) ticks, sized once (lazily, from the first resting
// price, recentred so the band straddles it). A price OUTSIDE that band falls
// back to a small std::map so the book stays CORRECT for any input — see the
// SideLadder fallback below. Real instruments trade in a tight, known band, so
// the fallback is essentially never exercised on a live feed; it is a
// correctness safety net, not a hot path. kCapacity (1<<17 ticks ≈ 3 MB/side)
// comfortably spans the synthetic feed's random-walking mid.
//
// best_bid / best_ask are tracked EXPLICITLY as an array index (best_idx_) and
// advanced incrementally: a new aggressive level may move the best to its slot;
// draining/cancelling the best level advances the index to the next occupied
// slot in the worse-price direction (a short scan over the typically tiny gap).
// So best-price lookup is O(1) and never descends a tree.
//
// The FIFO at each level is an INTRUSIVE doubly-linked list: the next/prev
// links live inside the resting node (OrderNode) itself, so neither insert nor
// erase allocates — they only splice pointers — and every node address is
// stable for the order's whole resting lifetime. The nodes come from an
// OrderPool free-list arena, so the hot path (rest / fill / cancel) performs
// ZERO heap allocation once the pool and band have warmed: a drained node is
// returned to the free list and the next rest() reuses it.
//
// A separate index maps each resting OrderId to its OrderNode*. The node is
// stable (pool-backed) and carries its own side/price, so cancel/modify reach
// any order — and its owning level — in O(1) without scanning a price level.

namespace lob {

// A resting order plus the intrusive FIFO links that thread it onto its price
// level. The links are part of the node (not a separate std::list cell), which
// is what makes insert/erase allocation-free and O(1). When the node is idle it
// lives on the pool free list, chained through `next`.
struct OrderNode {
    Order order;
    OrderNode* prev = nullptr;  // toward the front (earlier arrivals)
    OrderNode* next = nullptr;  // toward the back (later arrivals)
};

// A price level: the FIFO queue of orders resting at one price (an intrusive
// doubly-linked list of OrderNode, head = earliest arrival) together with their
// aggregate (summed) remaining quantity.
struct BookLevel {
    OrderNode* head = nullptr;  // earliest arrival (time priority)
    OrderNode* tail = nullptr;  // latest arrival
    Quantity total_qty = 0;     // sum of the orders' remaining quantity
};

// A fixed-address object pool / free-list arena for OrderNode. Storage is held
// in a std::deque so that growing it never relocates existing nodes (pointers
// handed out stay valid for the node's lifetime). acquire() pops a recycled
// node from the free list, or grows the deque by one when the list is empty;
// release() pushes a node back onto the free list. In steady state — where as
// many orders drain as arrive — acquire() always hits the free list and the
// hot path never touches the global allocator.
class OrderPool {
public:
    OrderNode* acquire() {
        if (free_ != nullptr) {
            OrderNode* node = free_;
            free_ = node->next;
            node->prev = nullptr;
            node->next = nullptr;
            return node;
        }
        return &storage_.emplace_back();
    }

    void release(OrderNode* node) {
        node->prev = nullptr;
        node->next = free_;
        free_ = node;
    }

private:
    std::deque<OrderNode> storage_;  // stable addresses; never relocates
    OrderNode* free_ = nullptr;      // free list, chained through next
};

// One side of the book as a price ladder. Bids and asks differ only in which
// direction is "better" (higher for bids, lower for asks); that single fact is
// captured by `is_bid_` and threaded through best-index tracking and the
// fallback ordering. The ladder owns the level storage and the explicit best
// index; the owning OrderBook owns the node pool and the id index, so the
// ladder never allocates and just splices nodes it is handed.
class SideLadder {
public:
    explicit SideLadder(Side side) : is_bid_(side == Side::Buy) {}

    // The price band spans this many ticks; one slot per tick. Sized for the
    // synthetic feed's mid (~10k, random-walking by a few k); out-of-band prices
    // spill to the fallback map, so correctness never depends on this number.
    static constexpr std::size_t kCapacity = 1u << 17;

    bool empty() const { return occupied_ == 0 && fallback_.empty(); }
    std::size_t depth() const { return occupied_ + fallback_.size(); }

    // The best (most aggressive) resting price, or nullopt when empty.
    std::optional<Price> best_price() const;

    // The front (earliest arrival) node of the best level, or nullptr if empty.
    OrderNode* front_node() const;

    // Splice an already-populated node (its order.price/quantity are set) onto
    // its level, updating the aggregate, occupancy and best index.
    void insert(OrderNode* node);

    // Decrement the front of the best level by qty. If that drains the order,
    // unlink it, retire the level if it becomes empty (advancing the best
    // index), and RETURN the drained node so the caller can recycle it and drop
    // its index entry; otherwise return nullptr.
    [[nodiscard]] OrderNode* fill_front(Quantity qty);

    // Remove an arbitrary node (reached via the id index) from its level,
    // fixing the aggregate, occupancy and — if its level was the best and
    // empties — the best index.
    void erase(OrderNode* node);

    // Lower a resting node's quantity to new_qty in place (time priority kept),
    // adjusting its level aggregate. Caller guarantees new_qty <= current.
    void reduce(OrderNode* node, Quantity new_qty);

    // Aggregate remaining quantity resting at exactly `price` (0 if none).
    Quantity volume_at(Price price) const;

    // Sum of total_qty over every level that satisfies `limit` (>= limit for a
    // bid ladder, <= limit for an ask ladder), walking best-first and stopping
    // at the first non-satisfying level.
    Quantity crossable_quantity(Price limit) const;

    // Visit f(Price, const BookLevel&) for every non-empty level (used by the
    // debug invariant audit; order is unspecified).
    template <class F>
    void for_each_level(F&& f) const {
        for (std::size_t i = 0; i < slots_.size(); ++i) {
            if (slots_[i].head != nullptr) {
                f(base_ + static_cast<Price>(i), slots_[i]);
            }
        }
        for (const auto& [price, level] : fallback_) {
            f(price, level);
        }
    }

private:
    // Is `price` within the pre-sized array band?
    bool in_band(Price price) const {
        return initialized_ && price >= base_ &&
               price < base_ + static_cast<Price>(kCapacity);
    }
    std::size_t slot_index(Price price) const {
        return static_cast<std::size_t>(price - base_);
    }
    // Allocate and centre the band on the first resting price.
    void init_band(Price price);
    // After the best level drained/emptied, move best_idx_ to the next occupied
    // slot in the worse-price direction. Precondition: occupied_ > 0.
    void advance_best();
    // Is array slot index `idx` strictly better than the current best_idx_?
    bool better_than_best(std::size_t idx) const {
        return is_bid_ ? idx > best_idx_ : idx < best_idx_;
    }

    // Splice helpers for the intrusive FIFO (pure pointer work, no allocation).
    static void list_push_back(BookLevel& level, OrderNode* node);
    static void list_erase(BookLevel& level, OrderNode* node);

    bool is_bid_;  // set once at construction (kept non-const so the book stays
                   // cleanly move-assignable; never mutated after).
    bool initialized_ = false;
    Price base_ = 0;                 // price of slot 0
    std::vector<BookLevel> slots_;   // [base_, base_+kCapacity); index = p-base_
    std::size_t occupied_ = 0;       // count of non-empty array slots
    std::size_t best_idx_ = 0;       // best occupied slot (valid iff occupied_>0)

    // Out-of-band prices (never hit by a realistic feed). std::map kept in
    // ascending price order; the bid ladder reads its best from the back.
    std::map<Price, BookLevel> fallback_;
};

class OrderBook {
public:
    OrderBook() = default;

    // Pool-backed node addresses and the free-list head would dangle if the
    // backing storage were copied, so the book is move-only. (Nothing in the
    // engine, tests or benchmarks copies a book; moving keeps node addresses
    // stable because a std::deque move transfers ownership without relocating.)
    OrderBook(const OrderBook&) = delete;
    OrderBook& operator=(const OrderBook&) = delete;
    OrderBook(OrderBook&&) = default;
    OrderBook& operator=(OrderBook&&) = default;

    // The public level type is retained as an alias so OrderBook::Level keeps
    // naming the same thing it always did.
    using Level = BookLevel;

    // Insert a fully-unmatched order onto its side of the book. The order is
    // appended to the back of its price level (preserving time priority) and
    // recorded in the index. The order's id must not already be resting.
    void rest(const Order& order);

    // The highest-priority resting order on `side`: the front (earliest arrival)
    // order of the best price level — best bid for Buy, best ask for Sell — or
    // nullptr when the side is empty. This is the order an incoming aggressor on
    // the opposite side matches against first. The pointer is valid until the
    // next mutation of that side (the underlying node is pool-stable, so it
    // survives changes to *other* nodes, but a fill that empties it frees it).
    const Order* front(Side side) const;

    // Apply a fill of `qty` units against the front resting order of `side`
    // (the one returned by front(side)). Decrements that order's remaining
    // quantity and the level aggregate. If the order is exhausted (reaches 0)
    // it is removed from its level and from the id index, its node returned to
    // the pool, and the level itself is retired once it becomes empty — so the
    // book never retains a zero-qty order or an empty level. `qty` must be > 0
    // and <= the front order's remaining quantity, and `side` non-empty.
    void fill_front(Side side, Quantity qty);

    // O(1) lookup of a resting order by id, returning a pointer to its node or
    // nullptr if the id is not currently resting. The pointer is valid until the
    // next mutation that touches this order's node (fill/cancel/reduce). Callers
    // that go on to mutate the book must copy out any fields they need first.
    const Order* get(OrderId id) const;

    // Remove a resting order entirely, in O(1) via the id index: detach its node
    // from the level's FIFO list, subtract its remaining quantity from the level
    // aggregate, retire the level if it becomes empty, return the node to the
    // pool, and erase the index entry. Returns false (and changes nothing) if
    // the id is not resting.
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
    SideLadder& side_ladder(Side side) { return side == Side::Buy ? bids_ : asks_; }
    const SideLadder& side_ladder(Side side) const {
        return side == Side::Buy ? bids_ : asks_;
    }

    SideLadder bids_{Side::Buy};
    SideLadder asks_{Side::Sell};

    // O(1) lookup from id to the resting order's pool node (flat open-addressing
    // hash, no per-entry allocation; see flat_id_map.hpp).
    FlatIdMap index_;

    // Free-list arena backing every resting node, so rest/fill/cancel allocate
    // nothing once warm.
    OrderPool pool_;
};

}  // namespace lob
