#include "lob/order_book.hpp"

namespace lob {

void OrderBook::rest(const Order& order) {
    if (order.side == Side::Buy) {
        // operator[] default-constructs the Level if this is a new price.
        Level& level = bids_[order.price];
        level.orders.push_back(order);
        level.total_qty += order.quantity;
        index_[order.id] = Locator{order.side, order.price,
                                    std::prev(level.orders.end())};
    } else {
        Level& level = asks_[order.price];
        level.orders.push_back(order);
        level.total_qty += order.quantity;
        index_[order.id] = Locator{order.side, order.price,
                                    std::prev(level.orders.end())};
    }
}

const Order* OrderBook::front(Side side) const {
    if (side == Side::Buy) {
        if (bids_.empty()) {
            return nullptr;
        }
        // begin() is the best (highest) bid level; its list is never empty
        // because fill_front pops a level as soon as it drains.
        return &bids_.begin()->second.orders.front();
    }
    if (asks_.empty()) {
        return nullptr;
    }
    // begin() is the best (lowest) ask level.
    return &asks_.begin()->second.orders.front();
}

void OrderBook::fill_front(Side side, Quantity qty) {
    if (side == Side::Buy) {
        auto level_it = bids_.begin();
        Level& level = level_it->second;
        Order& resting = level.orders.front();
        resting.quantity -= qty;
        level.total_qty -= qty;
        if (resting.quantity == 0) {
            index_.erase(resting.id);
            level.orders.pop_front();
            if (level.orders.empty()) {
                bids_.erase(level_it);
            }
        }
        return;
    }

    auto level_it = asks_.begin();
    Level& level = level_it->second;
    Order& resting = level.orders.front();
    resting.quantity -= qty;
    level.total_qty -= qty;
    if (resting.quantity == 0) {
        index_.erase(resting.id);
        level.orders.pop_front();
        if (level.orders.empty()) {
            asks_.erase(level_it);
        }
    }
}

const Order* OrderBook::get(OrderId id) const {
    auto it = index_.find(id);
    return it == index_.end() ? nullptr : &*it->second.it;
}

bool OrderBook::cancel(OrderId id) {
    auto idx_it = index_.find(id);
    if (idx_it == index_.end()) {
        return false;  // unknown / not resting.
    }
    const Locator& loc = idx_it->second;

    // The Locator carries the side and price, so we reach the owning level
    // directly — no scan. The stored list iterator is the order's own node.
    if (loc.side == Side::Buy) {
        auto level_it = bids_.find(loc.price);
        Level& level = level_it->second;
        level.total_qty -= loc.it->quantity;
        level.orders.erase(loc.it);
        if (level.orders.empty()) {
            bids_.erase(level_it);  // never keep an empty level around.
        }
    } else {
        auto level_it = asks_.find(loc.price);
        Level& level = level_it->second;
        level.total_qty -= loc.it->quantity;
        level.orders.erase(loc.it);
        if (level.orders.empty()) {
            asks_.erase(level_it);
        }
    }

    index_.erase(idx_it);
    return true;
}

bool OrderBook::reduce(OrderId id, Quantity new_qty) {
    auto idx_it = index_.find(id);
    if (idx_it == index_.end()) {
        return false;  // unknown / not resting.
    }
    const Locator& loc = idx_it->second;

    // Mutate the node in place — its position in the list is untouched, so time
    // priority is preserved — and keep the level aggregate in sync.
    Order& resting = *loc.it;
    Level& level = (loc.side == Side::Buy) ? bids_.find(loc.price)->second
                                           : asks_.find(loc.price)->second;
    level.total_qty -= (resting.quantity - new_qty);
    resting.quantity = new_qty;
    return true;
}

std::optional<Price> OrderBook::best_bid() const {
    if (bids_.empty()) {
        return std::nullopt;
    }
    // greater<> ordering: begin() is the highest bid.
    return bids_.begin()->first;
}

std::optional<Price> OrderBook::best_ask() const {
    if (asks_.empty()) {
        return std::nullopt;
    }
    // less<> ordering: begin() is the lowest ask.
    return asks_.begin()->first;
}

Quantity OrderBook::volume_at(Side side, Price price) const {
    if (side == Side::Buy) {
        auto it = bids_.find(price);
        return it == bids_.end() ? 0 : it->second.total_qty;
    }
    auto it = asks_.find(price);
    return it == asks_.end() ? 0 : it->second.total_qty;
}

Quantity OrderBook::crossable_quantity(Side side, Price limit) const {
    Quantity total = 0;
    if (side == Side::Sell) {
        // Asks are ordered lowest-first; accumulate while price <= limit (a
        // buyer's limit) and stop as soon as a level is priced above it.
        for (const auto& [price, level] : asks_) {
            if (price > limit) {
                break;
            }
            total += level.total_qty;
        }
    } else {
        // Bids are ordered highest-first; accumulate while price >= limit (a
        // seller's limit) and stop at the first level priced below it.
        for (const auto& [price, level] : bids_) {
            if (price < limit) {
                break;
            }
            total += level.total_qty;
        }
    }
    return total;
}

bool OrderBook::contains(OrderId id) const {
    return index_.find(id) != index_.end();
}

std::size_t OrderBook::depth(Side side) const {
    return side == Side::Buy ? bids_.size() : asks_.size();
}

bool OrderBook::check_invariants() const {
#ifdef NDEBUG
    // Compiled out in release builds: the audit is a Debug/test-only tool and
    // costs nothing here. See the declaration in order_book.hpp.
    return true;
#else
    std::size_t resting_count = 0;

    // Audit one side: walk every level in price order and cross-check each node
    // against the id index, accumulating the resting-order count as we go.
    const auto audit_side = [&](const auto& book_side, Side which) -> bool {
        for (const auto& [price, level] : book_side) {
            if (level.orders.empty()) {
                return false;  // an empty level should have been dropped.
            }
            Quantity sum = 0;
            for (const Order& order : level.orders) {
                if (order.quantity == 0) {
                    return false;  // a drained order should have been removed.
                }
                sum += order.quantity;
                ++resting_count;

                // Every resting node must have a matching index entry that
                // agrees on side/price and points at THIS exact node.
                auto it = index_.find(order.id);
                if (it == index_.end()) {
                    return false;
                }
                const Locator& loc = it->second;
                if (loc.side != which || loc.price != price) {
                    return false;
                }
                if (&*loc.it != &order) {
                    return false;
                }
            }
            // The level aggregate must equal the summed remaining quantity.
            if (level.total_qty != sum) {
                return false;
            }
        }
        return true;
    };

    if (!audit_side(bids_, Side::Buy)) {
        return false;
    }
    if (!audit_side(asks_, Side::Sell)) {
        return false;
    }

    // Index is a bijection with the resting nodes: with every node proven to
    // own a distinct index entry above (ids are unique while resting), equal
    // sizes rule out any orphaned / stale index entry.
    if (index_.size() != resting_count) {
        return false;
    }

    // The book must never be crossed at rest.
    if (!bids_.empty() && !asks_.empty()) {
        if (!(bids_.begin()->first < asks_.begin()->first)) {
            return false;
        }
    }

    return true;
#endif
}

}  // namespace lob
