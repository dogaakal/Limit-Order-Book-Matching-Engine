#include "lob/engine.hpp"

#include <algorithm>

namespace lob {

Quantity MatchingEngine::match(OrderId id, Side side, Quantity qty,
                               std::optional<Price> bound, Sequence seq,
                               std::vector<Trade>& fills) {
    // The aggressor crosses against the opposite side of the book.
    const Side opposite = (side == Side::Buy) ? Side::Sell : Side::Buy;

    Quantity remaining = qty;

    // Cross while we still have quantity AND a resting order exists on the
    // opposite side AND its price still satisfies our bound. front() always
    // returns the best-priced, earliest-arrival resting order, so repeatedly
    // matching its front walks the book in exact price-then-time order.
    while (remaining > 0) {
        const Order* resting = book_.front(opposite);
        if (resting == nullptr) {
            break;  // opposite side is empty — nothing to cross.
        }

        // Price check. A market order (no bound) crosses at any price. A limit
        // buy can only trade at or below its bound; a limit sell only at or
        // above. Because front() is the best opposite price, once it no longer
        // crosses, no worse-priced level will either, so we stop.
        if (bound.has_value()) {
            const bool crosses = (side == Side::Buy) ? (resting->price <= *bound)
                                                     : (resting->price >= *bound);
            if (!crosses) {
                break;
            }
        }

        // Trade at the resting (maker) price — the aggressor keeps any price
        // improvement — for the smaller of the two remaining quantities.
        const Quantity fill = std::min(remaining, resting->quantity);

        Trade trade;
        trade.aggressor_id = id;
        trade.resting_id = resting->id;
        trade.price = resting->price;
        trade.quantity = fill;
        trade.sequence = seq;
        fills.push_back(trade);

        remaining -= fill;
        // Decrement (and, if it drains, retire) the resting order. This may
        // invalidate `resting`; we must not touch it after this call.
        book_.fill_front(opposite, fill);
    }

    return remaining;
}

OrderResult MatchingEngine::submit_limit_core(OrderId id, Side side, Price price,
                                              Quantity qty, TimeInForce tif) {
    OrderResult result;
    result.id = id;

    // Validate up front. A non-positive price, a zero quantity, or an id that is
    // already live on the book is Rejected with no mutation and no sequence
    // consumed (see the duplicate-id / self-trade policy in engine.hpp). These
    // checks mirror the reason strings produced in submit_limit's emission.
    if (price <= 0 || qty == 0 || book_.contains(id)) {
        result.remaining_quantity = qty;
        result.status = OrderStatus::Rejected;
        return result;
    }

    // Stamp the order with its arrival sequence at submission time, before any
    // matching, so time priority reflects the order in which orders were
    // accepted by the engine.
    const Sequence seq = next_sequence_++;

    // Fill-or-kill is check-then-execute. Decide up front, WITHOUT mutating the
    // book, whether enough crossable volume exists to fill the entire order. If
    // not, reject immediately: no trades, no book changes, full remainder.
    if (tif == TimeInForce::FOK) {
        const Side opposite = (side == Side::Buy) ? Side::Sell : Side::Buy;
        if (book_.crossable_quantity(opposite, price) < qty) {
            result.remaining_quantity = qty;
            result.status = OrderStatus::Rejected;
            return result;
        }
    }

    const Quantity remaining = match(id, side, qty, price, seq, result.fills);
    result.remaining_quantity = remaining;

    if (remaining == 0) {
        // Fully filled — true for any GTC/IOC order that crossed completely, and
        // guaranteed for an FOK order that passed the volume check above.
        result.status = OrderStatus::Filled;
        return result;
    }

    // A surviving remainder on an FOK order would mean the pre-check disagreed
    // with the actual match — that must never happen, so it is left implicit
    // (remaining == 0 returned above). GTC and IOC reach here with quantity left.
    if (tif == TimeInForce::IOC) {
        // Immediate-or-cancel: cancel the remainder instead of resting it.
        result.status = result.fills.empty() ? OrderStatus::Cancelled
                                              : OrderStatus::PartiallyFilled;
        return result;
    }

    // GTC: rest the remainder so it provides liquidity until filled or cancelled.
    Order resting{};
    resting.id = id;
    resting.side = side;
    resting.type = OrderType::Limit;
    resting.tif = tif;
    resting.price = price;
    resting.quantity = remaining;
    resting.original_quantity = qty;
    resting.sequence = seq;
    book_.rest(resting);

    result.status = result.fills.empty() ? OrderStatus::Resting
                                         : OrderStatus::PartiallyFilled;
    return result;
}

OrderResult MatchingEngine::submit_limit(OrderId id, Side side, Price price,
                                         Quantity qty, TimeInForce tif) {
    OrderResult result = submit_limit_core(id, side, price, qty, tif);

    // Emit, in contract order (see events.hpp). Everything is gated by one null
    // check so an engine with no sink does no per-event work.
    if (sink_ != nullptr) {
        if (result.status == OrderStatus::Rejected) {
            // Pick the reason in the same precedence the core validates in:
            // validation first, then duplicate live id, then the FOK volume
            // check. These conditions are still observable post-call — a
            // duplicate id leaves the original still resting; a valid order that
            // failed only the FOK check never rested under `id`.
            std::string_view reason =
                (price <= 0 || qty == 0)
                    ? "invalid order: non-positive price or zero quantity"
                : book_.contains(id) ? "duplicate live order id"
                                     : "fill-or-kill: insufficient crossable "
                                       "volume";
            sink_->on_order_rejected(id, reason);
        } else {
            sink_->on_order_accepted(id, side, price, qty);
            for (const Trade& trade : result.fills) {
                sink_->on_trade(trade);
            }
            // An IOC order discards (cancels) whatever it could not fill now.
            if (tif == TimeInForce::IOC && result.remaining_quantity > 0) {
                sink_->on_order_cancelled(id);
            }
        }
    }
    return result;
}

bool MatchingEngine::cancel(OrderId id) {
    // All the structural work (and the "is it resting?" check) lives in the book,
    // which owns the id index; the engine just forwards.
    const bool removed = book_.cancel(id);
    // Only a cancel that actually removed a resting order is an observable event;
    // a no-op cancel (unknown id) emits nothing.
    if (removed && sink_ != nullptr) {
        sink_->on_order_cancelled(id);
    }
    return removed;
}

OrderResult MatchingEngine::modify(OrderId id, Price new_price,
                                   Quantity new_qty) {
    OrderResult result;
    result.id = id;

    const Order* existing = book_.get(id);
    if (existing == nullptr || new_qty == 0 || new_price <= 0) {
        // Unknown / non-resting id (never accepted, already filled, or already
        // cancelled), or invalid targets (zero quantity / non-positive price):
        // nothing to modify. We validate BEFORE touching the book so a rejected
        // modify — including the cancel-and-resubmit slow path below — never
        // leaves a half-applied change.
        result.remaining_quantity = 0;
        result.status = OrderStatus::Rejected;
        if (sink_ != nullptr) {
            sink_->on_order_rejected(
                id, "modify: id not resting, or non-positive price/quantity");
        }
        return result;
    }

    // Snapshot the fields we need: the cancel/reduce below may invalidate
    // `existing`, so we must not read through it afterwards.
    const Side side = existing->side;
    const Price old_price = existing->price;
    const Quantity old_qty = existing->quantity;

    // Fast path: a pure quantity decrease (or no-op) at the SAME price retains
    // time priority. Lower the resting size in place — the node never leaves its
    // spot in the FIFO queue — and report it still resting at the new size.
    if (new_price == old_price && new_qty <= old_qty) {
        book_.reduce(id, new_qty);
        result.remaining_quantity = new_qty;
        result.status = OrderStatus::Resting;
        if (sink_ != nullptr) {
            sink_->on_order_modified(id, new_price, new_qty);
        }
        return result;
    }

    // Otherwise the change forfeits time priority (a price move, or a size
    // increase). Cancel the old node and re-enter through the matching core:
    // same OrderId, but a NEW sequence (assigned inside submit_limit_core), so
    // it queues at the BACK of the new level — and may cross immediately if the
    // new price is now marketable. A resting order is always GTC (IOC/FOK never
    // rest), so we re-submit it as GTC.
    //
    // We deliberately use submit_limit_core (the non-emitting variant) so the
    // internal cancel + resubmit does NOT surface as a cancelled/accepted pair:
    // a modify is reported as a single on_order_modified, plus any trades a
    // re-priced aggressor produced.
    book_.cancel(id);
    result = submit_limit_core(id, side, new_price, new_qty, TimeInForce::GTC);
    if (sink_ != nullptr) {
        sink_->on_order_modified(id, new_price, new_qty);
        for (const Trade& trade : result.fills) {
            sink_->on_trade(trade);
        }
    }
    return result;
}

OrderResult MatchingEngine::submit_market(OrderId id, Side side, Quantity qty) {
    OrderResult result;
    result.id = id;

    // Validate up front: a zero quantity or an id already live on the book is
    // Rejected with no mutation and no sequence consumed (a market order carries
    // no price, so there is no price to validate). See the policy in engine.hpp.
    if (qty == 0 || book_.contains(id)) {
        result.remaining_quantity = qty;
        result.status = OrderStatus::Rejected;
        if (sink_ != nullptr) {
            sink_->on_order_rejected(id, qty == 0
                                             ? "invalid order: zero quantity"
                                             : "duplicate live order id");
        }
        return result;
    }

    const Sequence seq = next_sequence_++;

    // No price bound: a market order takes whatever the opposite side offers.
    const Quantity remaining =
        match(id, side, qty, std::nullopt, seq, result.fills);
    result.remaining_quantity = remaining;

    // A market order never rests; any remainder is simply cancelled.
    if (result.fills.empty()) {
        // Nothing traded — the opposite side was empty.
        result.status = OrderStatus::Rejected;
    } else if (remaining == 0) {
        result.status = OrderStatus::Filled;
    } else {
        result.status = OrderStatus::PartiallyFilled;
    }

    if (sink_ != nullptr) {
        if (result.status == OrderStatus::Rejected) {
            sink_->on_order_rejected(
                id, "market: no resting liquidity on the opposite side");
        } else {
            // A market order carries no limit price, so it is accepted at 0.
            sink_->on_order_accepted(id, side, /*price=*/0, qty);
            for (const Trade& trade : result.fills) {
                sink_->on_trade(trade);
            }
            // Any quantity the book could not satisfy is cancelled, not rested.
            if (result.remaining_quantity > 0) {
                sink_->on_order_cancelled(id);
            }
        }
    }
    return result;
}

}  // namespace lob
