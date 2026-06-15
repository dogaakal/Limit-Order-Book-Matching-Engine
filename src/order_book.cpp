#include "lob/order_book.hpp"

namespace lob {

// ---------------------------------------------------------------------------
// SideLadder — one side of the book as a price-indexed flat array.
// ---------------------------------------------------------------------------

void SideLadder::list_push_back(BookLevel& level, OrderNode* node) {
    node->next = nullptr;
    node->prev = level.tail;
    if (level.tail != nullptr) {
        level.tail->next = node;
    } else {
        level.head = node;  // first node in the level
    }
    level.tail = node;
}

void SideLadder::list_erase(BookLevel& level, OrderNode* node) {
    if (node->prev != nullptr) {
        node->prev->next = node->next;
    } else {
        level.head = node->next;
    }
    if (node->next != nullptr) {
        node->next->prev = node->prev;
    } else {
        level.tail = node->prev;
    }
    node->prev = nullptr;
    node->next = nullptr;
}

void SideLadder::init_band(Price price) {
    // Centre the band on the first resting price so it can grow either way, but
    // never start below tick 1 (valid order prices are positive; budgeting the
    // band below 1 would only waste slots).
    base_ = price - static_cast<Price>(kCapacity / 2);
    if (base_ < 1) {
        base_ = 1;
    }
    slots_.assign(kCapacity, BookLevel{});
    initialized_ = true;
}

void SideLadder::advance_best() {
    // Precondition: occupied_ > 0, so a worse-priced occupied slot exists. For a
    // bid the next best is the highest occupied slot below best_idx_; for an ask
    // the lowest occupied slot above it.
    if (is_bid_) {
        for (std::size_t i = best_idx_; i-- > 0;) {
            if (slots_[i].head != nullptr) {
                best_idx_ = i;
                return;
            }
        }
    } else {
        for (std::size_t i = best_idx_ + 1; i < slots_.size(); ++i) {
            if (slots_[i].head != nullptr) {
                best_idx_ = i;
                return;
            }
        }
    }
}

void SideLadder::insert(OrderNode* node) {
    const Price price = node->order.price;
    if (!initialized_) {
        init_band(price);
    }

    if (in_band(price)) {
        const std::size_t idx = slot_index(price);
        BookLevel& level = slots_[idx];
        const bool was_empty = (level.head == nullptr);
        list_push_back(level, node);
        level.total_qty += node->order.quantity;
        if (was_empty) {
            // A new occupied slot: it becomes the best if the side was empty or
            // it is more aggressive than the current best.
            if (occupied_ == 0 || better_than_best(idx)) {
                best_idx_ = idx;
            }
            ++occupied_;
        }
        return;
    }

    // Out-of-band: park it in the fallback map (correctness safety net).
    BookLevel& level = fallback_[price];
    list_push_back(level, node);
    level.total_qty += node->order.quantity;
}

std::optional<Price> SideLadder::best_price() const {
    const bool has_arr = occupied_ > 0;
    const bool has_fb = !fallback_.empty();
    if (!has_arr && !has_fb) {
        return std::nullopt;
    }
    if (has_arr && !has_fb) {
        return base_ + static_cast<Price>(best_idx_);
    }
    // Fallback's best is its highest price for a bid, lowest for an ask.
    const Price fb = is_bid_ ? std::prev(fallback_.end())->first
                             : fallback_.begin()->first;
    if (!has_arr) {
        return fb;
    }
    const Price arr = base_ + static_cast<Price>(best_idx_);
    return is_bid_ ? std::max(arr, fb) : std::min(arr, fb);
}

OrderNode* SideLadder::front_node() const {
    const bool has_arr = occupied_ > 0;
    const bool has_fb = !fallback_.empty();
    if (!has_arr && !has_fb) {
        return nullptr;
    }
    if (has_arr && !has_fb) {
        return slots_[best_idx_].head;
    }
    auto fb_it = is_bid_ ? std::prev(fallback_.end()) : fallback_.begin();
    if (!has_arr) {
        return fb_it->second.head;
    }
    const Price arr = base_ + static_cast<Price>(best_idx_);
    const bool arr_better = is_bid_ ? (arr >= fb_it->first) : (arr <= fb_it->first);
    return arr_better ? slots_[best_idx_].head : fb_it->second.head;
}

OrderNode* SideLadder::fill_front(Quantity qty) {
    // Resolve where the best level lives (array slot vs fallback entry), since
    // the post-drain bookkeeping differs.
    const bool has_arr = occupied_ > 0;
    bool from_array;
    if (!has_arr) {
        from_array = false;
    } else if (fallback_.empty()) {
        from_array = true;
    } else {
        auto fb_it = is_bid_ ? std::prev(fallback_.end()) : fallback_.begin();
        const Price arr = base_ + static_cast<Price>(best_idx_);
        from_array = is_bid_ ? (arr >= fb_it->first) : (arr <= fb_it->first);
    }

    BookLevel& level = from_array ? slots_[best_idx_]
                                  : (is_bid_ ? std::prev(fallback_.end())->second
                                             : fallback_.begin()->second);
    OrderNode* node = level.head;
    node->order.quantity -= qty;
    level.total_qty -= qty;
    if (node->order.quantity != 0) {
        return nullptr;  // partial fill, order stays at the front
    }

    list_erase(level, node);
    if (level.head == nullptr) {
        // Level drained: retire it.
        if (from_array) {
            --occupied_;
            if (occupied_ > 0) {
                advance_best();
            }
        } else {
            fallback_.erase(is_bid_ ? std::prev(fallback_.end())
                                    : fallback_.begin());
        }
    }
    return node;
}

void SideLadder::erase(OrderNode* node) {
    const Price price = node->order.price;
    if (in_band(price)) {
        const std::size_t idx = slot_index(price);
        BookLevel& level = slots_[idx];
        level.total_qty -= node->order.quantity;
        list_erase(level, node);
        if (level.head == nullptr) {
            --occupied_;
            // If we just emptied the best slot, move to the next occupied one.
            if (idx == best_idx_ && occupied_ > 0) {
                advance_best();
            }
        }
        return;
    }

    auto it = fallback_.find(price);
    BookLevel& level = it->second;
    level.total_qty -= node->order.quantity;
    list_erase(level, node);
    if (level.head == nullptr) {
        fallback_.erase(it);
    }
}

void SideLadder::reduce(OrderNode* node, Quantity new_qty) {
    const Price price = node->order.price;
    BookLevel& level = in_band(price) ? slots_[slot_index(price)]
                                      : fallback_.find(price)->second;
    level.total_qty -= (node->order.quantity - new_qty);
    node->order.quantity = new_qty;
}

Quantity SideLadder::volume_at(Price price) const {
    if (in_band(price)) {
        return slots_[slot_index(price)].total_qty;
    }
    auto it = fallback_.find(price);
    return it == fallback_.end() ? 0 : it->second.total_qty;
}

Quantity SideLadder::crossable_quantity(Price limit) const {
    Quantity total = 0;

    // Array part: walk from the best slot toward `limit`, stopping at the first
    // level that no longer satisfies it (slots are price-sorted by construction).
    if (occupied_ > 0) {
        if (is_bid_) {
            for (std::size_t i = best_idx_;; --i) {
                if (base_ + static_cast<Price>(i) < limit) {
                    break;
                }
                total += slots_[i].total_qty;
                if (i == 0) {
                    break;
                }
            }
        } else {
            for (std::size_t i = best_idx_; i < slots_.size(); ++i) {
                if (base_ + static_cast<Price>(i) > limit) {
                    break;
                }
                total += slots_[i].total_qty;
            }
        }
    }

    // Fallback part (almost always empty): same predicate, independently sorted.
    if (!fallback_.empty()) {
        if (is_bid_) {
            for (auto it = fallback_.rbegin(); it != fallback_.rend(); ++it) {
                if (it->first < limit) {
                    break;
                }
                total += it->second.total_qty;
            }
        } else {
            for (const auto& [price, level] : fallback_) {
                if (price > limit) {
                    break;
                }
                total += level.total_qty;
            }
        }
    }
    return total;
}

// ---------------------------------------------------------------------------
// OrderBook — thin dispatch over the two ladders, the pool and the id index.
// ---------------------------------------------------------------------------

void OrderBook::rest(const Order& order) {
    OrderNode* node = pool_.acquire();
    node->order = order;
    side_ladder(order.side).insert(node);
    index_.insert(order.id, node);
}

const Order* OrderBook::front(Side side) const {
    OrderNode* node = side_ladder(side).front_node();
    return node == nullptr ? nullptr : &node->order;
}

void OrderBook::fill_front(Side side, Quantity qty) {
    OrderNode* drained = side_ladder(side).fill_front(qty);
    if (drained != nullptr) {
        index_.erase(drained->order.id);
        pool_.release(drained);
    }
}

const Order* OrderBook::get(OrderId id) const {
    OrderNode* node = index_.find(id);
    return node == nullptr ? nullptr : &node->order;
}

bool OrderBook::cancel(OrderId id) {
    OrderNode* node = index_.find(id);
    if (node == nullptr) {
        return false;  // unknown / not resting.
    }
    side_ladder(node->order.side).erase(node);
    pool_.release(node);
    index_.erase(id);
    return true;
}

bool OrderBook::reduce(OrderId id, Quantity new_qty) {
    OrderNode* node = index_.find(id);
    if (node == nullptr) {
        return false;  // unknown / not resting.
    }
    side_ladder(node->order.side).reduce(node, new_qty);
    return true;
}

std::optional<Price> OrderBook::best_bid() const { return bids_.best_price(); }
std::optional<Price> OrderBook::best_ask() const { return asks_.best_price(); }

Quantity OrderBook::volume_at(Side side, Price price) const {
    return side_ladder(side).volume_at(price);
}

Quantity OrderBook::crossable_quantity(Side side, Price limit) const {
    return side_ladder(side).crossable_quantity(limit);
}

bool OrderBook::contains(OrderId id) const {
    return index_.find(id) != nullptr;
}

std::size_t OrderBook::depth(Side side) const {
    return side_ladder(side).depth();
}

bool OrderBook::check_invariants() const {
#ifdef NDEBUG
    // Compiled out in release builds: the audit is a Debug/test-only tool and
    // costs nothing here. See the declaration in order_book.hpp.
    return true;
#else
    std::size_t resting_count = 0;

    // Audit one side: walk every non-empty level and cross-check each node
    // against the id index, accumulating the resting-order count as we go.
    const auto audit_side = [&](const SideLadder& ladder, Side which) -> bool {
        bool ok = true;
        ladder.for_each_level([&](Price price, const BookLevel& level) {
            if (!ok) {
                return;
            }
            if (level.head == nullptr) {
                ok = false;  // an empty level should never be visited.
                return;
            }
            Quantity sum = 0;
            OrderNode* prev = nullptr;
            for (OrderNode* node = level.head; node != nullptr;
                 node = node->next) {
                if (node->prev != prev) {  // links must be consistent.
                    ok = false;
                    return;
                }
                prev = node;
                const Order& order = node->order;
                if (order.quantity == 0) {
                    ok = false;  // a drained order should have been removed.
                    return;
                }
                sum += order.quantity;
                ++resting_count;

                // Every resting node must have a matching index entry that
                // agrees on side/price and points at THIS exact node.
                const OrderNode* indexed = index_.find(order.id);
                if (indexed == nullptr) {
                    ok = false;
                    return;
                }
                if (indexed != node || indexed->order.side != which ||
                    indexed->order.price != price) {
                    ok = false;
                    return;
                }
            }
            if (level.tail != prev || level.total_qty != sum) {
                ok = false;
            }
        });
        return ok;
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
    const auto bb = bids_.best_price();
    const auto ba = asks_.best_price();
    if (bb.has_value() && ba.has_value() && !(*bb < *ba)) {
        return false;
    }

    return true;
#endif
}

}  // namespace lob
