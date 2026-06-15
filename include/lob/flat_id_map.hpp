#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "lob/types.hpp"

// A flat, open-addressing hash map from OrderId to a non-owning pointer, used as
// the order-id index inside OrderBook. It replaces std::unordered_map, which the
// profile flagged on two counts: it allocates a node on every insert (and frees
// it on every erase) — adding to the per-order heap traffic this optimization
// pass is removing — and its probe/erase cost showed up directly.
//
// This map stores its entries inline in a single contiguous std::vector, so a
// lookup touches one cache line in the common (no-collision) case and never
// chases a node pointer or hits the allocator on the hot path. It uses:
//
//   * linear probing (cache-friendly: collisions resolve in adjacent slots);
//   * a splitmix64 finalizer to scatter the dense, monotonically-increasing ids
//     the engine hands out (raw modulo would cluster them);
//   * BACKWARD-SHIFT deletion rather than tombstones, so a long run of
//     insert/erase churn (exactly the feed's pattern) never degrades the table
//     with deleted markers — erased slots are genuinely reclaimed.
//
// An empty slot is encoded by a null value pointer; every live order maps to a
// real node, so null unambiguously means "empty". The table grows (rehash to 2x)
// when load would exceed kMaxLoadNum/kMaxLoadDen.

namespace lob {

struct OrderNode;  // defined in order_book.hpp; we only hold pointers.

class FlatIdMap {
public:
    FlatIdMap() { slots_.assign(kInitialCapacity, Slot{}); }

    std::size_t size() const { return size_; }

    // Look up `id`; returns the stored pointer or nullptr if absent.
    OrderNode* find(OrderId id) const {
        const std::size_t mask = slots_.size() - 1;
        std::size_t i = hash(id) & mask;
        while (slots_[i].val != nullptr) {
            if (slots_[i].key == id) {
                return slots_[i].val;
            }
            i = (i + 1) & mask;
        }
        return nullptr;
    }

    // Insert or overwrite `id` -> `val`. `val` must be non-null.
    void insert(OrderId id, OrderNode* val) {
        if ((size_ + 1) * kMaxLoadDen > slots_.size() * kMaxLoadNum) {
            grow();
        }
        const std::size_t mask = slots_.size() - 1;
        std::size_t i = hash(id) & mask;
        while (slots_[i].val != nullptr) {
            if (slots_[i].key == id) {
                slots_[i].val = val;  // overwrite existing
                return;
            }
            i = (i + 1) & mask;
        }
        slots_[i].key = id;
        slots_[i].val = val;
        ++size_;
    }

    // Erase `id` if present, reclaiming its slot via backward-shift so no
    // tombstone is left behind. Returns true if an entry was removed.
    bool erase(OrderId id) {
        const std::size_t mask = slots_.size() - 1;
        std::size_t i = hash(id) & mask;
        while (slots_[i].val != nullptr) {
            if (slots_[i].key == id) {
                remove_at(i, mask);
                --size_;
                return true;
            }
            i = (i + 1) & mask;
        }
        return false;
    }

private:
    struct Slot {
        OrderId key = 0;
        OrderNode* val = nullptr;  // nullptr == empty slot
    };

    static constexpr std::size_t kInitialCapacity = 1u << 10;  // power of two
    static constexpr std::size_t kMaxLoadNum = 7;              // grow past 70%
    static constexpr std::size_t kMaxLoadDen = 10;

    static std::uint64_t hash(OrderId id) {
        std::uint64_t x = id;
        x ^= x >> 30;
        x *= 0xbf58476d1ce4e5b9ULL;
        x ^= x >> 27;
        x *= 0x94d049bb133111ebULL;
        x ^= x >> 31;
        return x;
    }

    // Backward-shift deletion for linear probing (the canonical algorithm):
    // walk forward from the hole, pulling back any element whose home slot lets
    // it legally sit in the gap, until an empty slot closes the cluster.
    void remove_at(std::size_t i, std::size_t mask) {
        std::size_t j = i;
        for (;;) {
            j = (j + 1) & mask;
            if (slots_[j].val == nullptr) {
                break;
            }
            const std::size_t k = hash(slots_[j].key) & mask;
            // Keep slots_[j] where it is iff its home k lies cyclically in (i, j].
            const bool in_range =
                (i <= j) ? (i < k && k <= j) : (i < k || k <= j);
            if (in_range) {
                continue;
            }
            slots_[i] = slots_[j];
            i = j;
        }
        slots_[i] = Slot{};
    }

    void grow() {
        std::vector<Slot> old = std::move(slots_);
        slots_.assign(old.size() * 2, Slot{});
        size_ = 0;
        for (const Slot& s : old) {
            if (s.val != nullptr) {
                insert(s.key, s.val);
            }
        }
    }

    std::vector<Slot> slots_;
    std::size_t size_ = 0;
};

}  // namespace lob
