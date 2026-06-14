#pragma once

#include <cstdint>
#include <vector>

// Core domain types for the lob_core matching engine.
//
// This header is intentionally header-only and dependency-free (only the C++
// standard library) so every other component — the engine, apps, tests and
// benchmarks — can share a single, lightweight vocabulary of types.
//
// ----------------------------------------------------------------------------
// Price-time priority
// ----------------------------------------------------------------------------
// The matching engine ranks orders by *price-time priority* (also called
// FIFO / "first-in, first-out" priority):
//
//   1. Price priority: a more aggressive price always trades first. For bids
//      (buyers) a higher Price ranks ahead of a lower one; for asks (sellers)
//      a lower Price ranks ahead of a higher one.
//   2. Time priority: among orders resting at the *same* price level, the order
//      that arrived earlier trades first. Arrival order is captured by the
//      monotonically increasing `Sequence` stamped on each order as it is
//      accepted, so ties on price are broken deterministically by sequence.
//
// Keeping `Sequence` as an explicit field (rather than relying on, say, an
// OrderId that a client controls) means time priority is decided solely by the
// engine and cannot be gamed by re-using or back-dating ids.

namespace lob {

// Which side of the book an order sits on.
enum class Side {
    Buy,
    Sell,
};

// How the order is priced / executed.
enum class OrderType {
    Limit,   // execute only at the specified price or better
    Market,  // execute immediately against the best available price(s)
};

// How long the order remains active.
enum class TimeInForce {
    GTC,  // good-till-cancel: rest on the book until filled or cancelled
    IOC,  // immediate-or-cancel: fill what it can now, cancel the remainder
    FOK,  // fill-or-kill: fill the entire quantity immediately or cancel all
};

// Client/engine-facing identifier for a single order.
using OrderId = std::uint64_t;

// Price expressed in integer ticks (the smallest tradable price increment),
// NOT a floating-point value, and deliberately so:
//
//   * Floating-point can't represent most decimal prices exactly (e.g. 0.10),
//     so equality comparisons — which matching relies on constantly when
//     deciding whether two orders cross at the same price — become unreliable.
//   * Repeated addition/subtraction of prices and notional values accumulates
//     rounding error, which is unacceptable for an exchange that must reconcile
//     to the cent.
//
// Representing price as a signed integer count of ticks makes every comparison
// and arithmetic operation exact. The mapping from ticks to a display currency
// value (tick size) lives outside this type. It is signed so that price deltas
// and spreads can be expressed without underflow surprises.
using Price = std::int64_t;

// A number of units (order size, fill size). Quantities are never negative.
using Quantity = std::uint64_t;

// Monotonically increasing arrival sequence number assigned by the engine.
// Used to enforce time priority among orders resting at the same price.
using Sequence = std::uint64_t;

// A single order, either resting on the book or being submitted.
struct Order {
    OrderId id = 0;
    Side side = Side::Buy;
    OrderType type = OrderType::Limit;
    TimeInForce tif = TimeInForce::GTC;
    Price price = 0;
    Quantity quantity = 0;           // remaining (unfilled) quantity
    Quantity original_quantity = 0;  // size at submission, never mutated
    Sequence sequence = 0;           // arrival stamp for time priority
};

// A single execution (match) between an incoming aggressor and a resting order.
// The trade always prints at the resting order's price (price-time priority:
// the order that was on the book first sets the price).
struct Trade {
    OrderId aggressor_id = 0;  // incoming order that initiated the match
    OrderId resting_id = 0;    // order that was already on the book
    Price price = 0;           // execution price (resting order's price)
    Quantity quantity = 0;     // units exchanged in this execution
    Sequence sequence = 0;     // arrival sequence of the aggressor

    // Field-wise equality, so trades can be compared directly in tests and in
    // the recorded event stream (see events.hpp) without spelling out each field.
    bool operator==(const Trade&) const = default;
};

// Outcome of submitting an order.
enum class OrderStatus {
    Filled,           // fully executed, nothing left to rest
    PartiallyFilled,  // some quantity executed, remainder rested or cancelled
    Resting,          // no immediate execution; order sits on the book
    Rejected,         // not accepted (e.g. FOK that could not fill in full)
    Cancelled,        // accepted then cancelled (e.g. IOC leftover)
};

// Result returned to the caller when an order is submitted.
struct OrderResult {
    OrderId id = 0;                  // id of the submitted order
    std::vector<Trade> fills;        // executions generated by this submission
    Quantity remaining_quantity = 0; // quantity still unfilled
    OrderStatus status = OrderStatus::Rejected;
};

}  // namespace lob
