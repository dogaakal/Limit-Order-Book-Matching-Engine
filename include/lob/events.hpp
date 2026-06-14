#pragma once

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "lob/types.hpp"

// The event-emission layer lets the matching engine stream what it does to
// arbitrary consumers — a console logger, an in-memory recorder, and (later) the
// Python binding — without the engine knowing or caring who is listening.
//
// ----------------------------------------------------------------------------
// Why an abstract interface and not std::function
// ----------------------------------------------------------------------------
// The engine holds a single `EventSink*` (see MatchingEngine), defaulting to
// nullptr. Two reasons this beats a std::function-per-event design:
//
//   1. Zero overhead when nobody is listening. On the hot path the engine emits
//      events only behind `if (sink_ != nullptr)`. A single, perfectly
//      predicted branch (always-null in benchmarks, always-non-null in
//      production) gates ALL emission — no work, no allocation, no indirection
//      when no sink is attached. Five separate std::function members would each
//      carry their own (possibly heap-allocated) type-erased state and an
//      empty-check per call even when unused.
//   2. The five callbacks form one cohesive observer contract; grouping them in
//      one virtual interface is clearer than juggling five independent
//      std::function slots, and a consumer implements them together.
//
// The engine does NOT own the sink: the caller keeps it alive for the engine's
// lifetime. That is exactly what a borrowed raw pointer expresses.
//
// IMPORTANT: sinks must never do file or console I/O on the hot path. The
// RecordingSink below only appends to memory; a CLI can drain and print it
// later, off the critical path.
//
// ----------------------------------------------------------------------------
// Emission contract (what the engine guarantees about order and contents)
// ----------------------------------------------------------------------------
// Per public engine operation, in this exact order:
//
//   submit_limit (accepted):  on_order_accepted, then one on_trade per fill (in
//                             execution order), then — for an IOC order with an
//                             unfilled remainder — on_order_cancelled.
//   submit_limit (FOK reject):on_order_rejected only (no accept, no book change).
//   submit_market (traded):   on_order_accepted (price 0 == no limit), then one
//                             on_trade per fill, then on_order_cancelled if any
//                             remainder is left (a market order never rests).
//   submit_market (no liq.):  on_order_rejected only.
//   cancel (success):         on_order_cancelled. A no-op cancel (id not
//                             resting) emits nothing.
//   modify (success):         on_order_modified(id, new_price, new_qty), then
//                             one on_trade per fill if a re-priced order crossed.
//                             A modify is reported as a SINGLE on_order_modified
//                             regardless of whether it took the in-place fast
//                             path or the cancel-and-resubmit slow path: the
//                             internal cancel/resubmit is an implementation
//                             detail and never surfaces as cancelled/accepted.
//   modify (reject):          on_order_rejected only (unknown id / zero qty).

namespace lob {

// The observer interface the engine emits through. Implement it to consume the
// event stream. All methods are pure: a sink must handle every event kind.
class EventSink {
public:
    virtual ~EventSink() = default;

    // A single execution printed by the engine (maker price, matched size).
    virtual void on_trade(const Trade& trade) = 0;

    // An order was admitted into the matching process. For a market order the
    // price is 0 (it carries no limit). Fired before any of that order's trades.
    virtual void on_order_accepted(OrderId id, Side side, Price price,
                                   Quantity quantity) = 0;

    // A resting order left the book (explicit cancel, or an IOC/market
    // remainder that the engine discards instead of resting).
    virtual void on_order_cancelled(OrderId id) = 0;

    // A resting order was modified to a new price and/or quantity. The price and
    // quantity are the REQUESTED target values, not any post-trade remainder.
    virtual void on_order_modified(OrderId id, Price price,
                                   Quantity quantity) = 0;

    // An order was refused outright (no trades, no book mutation): an FOK that
    // could not fill in full, a market order with no opposite liquidity, or a
    // modify of an unknown/non-resting id. `reason` is a short human-readable
    // explanation and is only valid for the duration of the call.
    virtual void on_order_rejected(OrderId id, std::string_view reason) = 0;
};

// A sink that discards everything. Default behaviour for a consumer that needs a
// non-null sink but wants no observation. Note that the cheapest path of all is
// simply attaching NO sink (a null pointer), which the engine special-cases to
// do no per-event work at all; NullSink still pays the virtual-call cost, so the
// engine itself defaults to a null pointer rather than to a NullSink.
class NullSink final : public EventSink {
public:
    void on_trade(const Trade&) override {}
    void on_order_accepted(OrderId, Side, Price, Quantity) override {}
    void on_order_cancelled(OrderId) override {}
    void on_order_modified(OrderId, Price, Quantity) override {}
    void on_order_rejected(OrderId, std::string_view) override {}
};

// ----------------------------------------------------------------------------
// Recorded events
// ----------------------------------------------------------------------------
// A single tagged record capturing one emitted event. RecordingSink stores these
// in ONE ordered vector rather than a separate vector per event kind: the value
// of recording is the *interleaved* stream (a trade between two accepts, a
// cancel after a partial fill), and a single ordered container is what lets a
// test assert the exact sequence across kinds. Per-kind vectors would throw away
// the very ordering we want to verify.
enum class EventType {
    OrderAccepted,
    Trade,
    OrderCancelled,
    OrderModified,
    OrderRejected,
};

struct Event {
    EventType type = EventType::OrderRejected;

    OrderId id = 0;               // subject order id (all kinds)
    Side side = Side::Buy;        // OrderAccepted
    Price price = 0;              // OrderAccepted, OrderModified
    Quantity quantity = 0;        // OrderAccepted, OrderModified
    lob::Trade trade{};           // Trade
    std::string reason;           // OrderRejected

    // Defaulted field-wise equality. Because every factory below leaves the
    // fields irrelevant to its kind at their defaults, two events compare equal
    // iff they are the same kind with the same payload — exactly what a stream
    // assertion needs.
    bool operator==(const Event&) const = default;

    static Event accepted(OrderId id, Side side, Price price, Quantity qty) {
        Event e;
        e.type = EventType::OrderAccepted;
        e.id = id;
        e.side = side;
        e.price = price;
        e.quantity = qty;
        return e;
    }

    static Event make_trade(const Trade& t) {
        Event e;
        e.type = EventType::Trade;
        e.id = t.aggressor_id;
        e.trade = t;
        return e;
    }

    static Event cancelled(OrderId id) {
        Event e;
        e.type = EventType::OrderCancelled;
        e.id = id;
        return e;
    }

    static Event modified(OrderId id, Price price, Quantity qty) {
        Event e;
        e.type = EventType::OrderModified;
        e.id = id;
        e.price = price;
        e.quantity = qty;
        return e;
    }

    static Event rejected(OrderId id, std::string_view reason) {
        Event e;
        e.type = EventType::OrderRejected;
        e.id = id;
        e.reason = std::string(reason);
        return e;
    }
};

// A sink that appends every event to an in-memory vector, in emission order.
// Used by tests (assert the exact stream) and for inspection; a CLI can drain()
// and print it off the hot path. Appending is the only work it does — no I/O.
class RecordingSink final : public EventSink {
public:
    void on_trade(const Trade& t) override {
        events_.push_back(Event::make_trade(t));
    }
    void on_order_accepted(OrderId id, Side side, Price price,
                           Quantity qty) override {
        events_.push_back(Event::accepted(id, side, price, qty));
    }
    void on_order_cancelled(OrderId id) override {
        events_.push_back(Event::cancelled(id));
    }
    void on_order_modified(OrderId id, Price price, Quantity qty) override {
        events_.push_back(Event::modified(id, price, qty));
    }
    void on_order_rejected(OrderId id, std::string_view reason) override {
        events_.push_back(Event::rejected(id, reason));
    }

    // The recorded stream, in emission order.
    const std::vector<Event>& events() const { return events_; }

    // Drop every recorded event.
    void clear() { events_.clear(); }

    // Move the recorded events out, leaving the sink empty — what a CLI uses to
    // consume the buffer and print it without copying.
    std::vector<Event> drain() { return std::exchange(events_, {}); }

private:
    std::vector<Event> events_;
};

}  // namespace lob
