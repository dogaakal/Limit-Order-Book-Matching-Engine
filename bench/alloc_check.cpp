#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <new>

#include "lob/engine.hpp"
#include "lob/types.hpp"

// Requirement #4 of the optimization pass: prove the engine's book hot path
// (submit-rest / cancel / reduce) performs ZERO heap allocation in steady state.
//
// We install a global operator new/delete that, when armed, counts allocations.
// The engine is first WARMED — its node pool, id-index table and price-ladder
// band are all grown to steady size with counting OFF — and only then do we arm
// the counter and run a churn region that keeps a fixed working set resting
// (cancel one, submit one, repeat). If the pool recycles nodes, the index
// reuses slots and the ladder reuses level slots as designed, the region must
// allocate nothing. Any allocation fails the check (non-zero exit), so CTest
// catches a regression that reintroduces hidden heap traffic.
//
// Honest scope: a *matching* submit still allocates the std::vector<Trade> in
// its OrderResult — that buffer is part of the public API return type, not a
// book internal, and is unchanged from the baseline. This check therefore
// exercises the resting/cancel path, which is the allocation-free core; the
// final region below measures (without asserting) the matching path so the one
// remaining, API-mandated allocation is visible rather than hidden.

namespace {
std::atomic<bool> g_armed{false};
std::atomic<std::uint64_t> g_allocs{0};

inline void* counted_malloc(std::size_t n) {
    if (g_armed.load(std::memory_order_relaxed)) {
        g_allocs.fetch_add(1, std::memory_order_relaxed);
    }
    void* p = std::malloc(n == 0 ? 1 : n);
    if (p == nullptr) {
        throw std::bad_alloc();
    }
    return p;
}
}  // namespace

void* operator new(std::size_t n) { return counted_malloc(n); }
void* operator new[](std::size_t n) { return counted_malloc(n); }
void* operator new(std::size_t n, const std::nothrow_t&) noexcept {
    if (g_armed.load(std::memory_order_relaxed)) {
        g_allocs.fetch_add(1, std::memory_order_relaxed);
    }
    return std::malloc(n == 0 ? 1 : n);
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }

namespace {

using namespace lob;

// A fixed working set of resting buy limits, all comfortably below any ask and
// inside the ladder band, so none cross and each simply rests.
constexpr Price kBase = 10'000;
constexpr std::uint64_t kWorkingSet = 50'000;  // resting orders kept alive
constexpr std::uint64_t kChurnOps = 2'000'000;  // cancel+submit pairs, armed

std::uint64_t arm_and_churn() {
    MatchingEngine engine;  // null sink: no emission

    // --- Warm up (counting OFF): grow the pool, index and band to steady size
    // by resting the whole working set once. ---
    OrderId next_id = 1;
    for (std::uint64_t i = 0; i < kWorkingSet; ++i) {
        const Price price = kBase - static_cast<Price>(i % 128);
        engine.submit_limit(next_id++, Side::Buy, price, 10, TimeInForce::GTC);
    }

    // --- Measured region (counting ON): keep the working set size constant by
    // cancelling the oldest live id and resting a fresh one each iteration. The
    // pool free list, the index slots and the ladder slots are all recycled. ---
    OrderId oldest = 1;
    g_allocs.store(0, std::memory_order_relaxed);
    g_armed.store(true, std::memory_order_relaxed);
    for (std::uint64_t i = 0; i < kChurnOps; ++i) {
        engine.cancel(oldest++);
        const Price price = kBase - static_cast<Price>(i % 128);
        engine.submit_limit(next_id++, Side::Buy, price, 10, TimeInForce::GTC);
    }
    g_armed.store(false, std::memory_order_relaxed);
    return g_allocs.load(std::memory_order_relaxed);
}

// Separately measure the matching path so the one remaining (API-mandated)
// allocation — the OrderResult fills vector — is reported, not hidden.
std::uint64_t arm_and_match() {
    MatchingEngine engine;
    // Rest a deep ask level, then warm by crossing some of it.
    for (std::uint64_t i = 0; i < 200'000; ++i) {
        engine.submit_limit(i + 1, Side::Sell, kBase, 1, TimeInForce::GTC);
    }
    OrderId aggr = 1'000'000;
    g_allocs.store(0, std::memory_order_relaxed);
    g_armed.store(true, std::memory_order_relaxed);
    constexpr std::uint64_t kCrosses = 50'000;
    for (std::uint64_t i = 0; i < kCrosses; ++i) {
        // Each IOC buy crosses 4 resting orders -> 4 fills -> one fills vector.
        engine.submit_limit(aggr++, Side::Buy, kBase, 4, TimeInForce::IOC);
    }
    g_armed.store(false, std::memory_order_relaxed);
    return g_allocs.load(std::memory_order_relaxed);
}

}  // namespace

int main() {
    const std::uint64_t churn_allocs = arm_and_churn();
    const std::uint64_t match_allocs = arm_and_match();

    std::printf("alloc-check: book hot path (rest+cancel churn, %llu ops): "
                "%llu allocations\n",
                static_cast<unsigned long long>(kChurnOps),
                static_cast<unsigned long long>(churn_allocs));
    std::printf("alloc-check: matching path (50000 crossing submits): "
                "%llu allocations (API-mandated OrderResult.fills vectors)\n",
                static_cast<unsigned long long>(match_allocs));

    if (churn_allocs != 0) {
        std::printf("FAIL: book hot path allocated on the steady-state region\n");
        return 1;
    }
    std::printf("PASS: book hot path is allocation-free in steady state\n");
    return 0;
}
