#include <benchmark/benchmark.h>

#include <cstdint>
#include <memory>
#include <vector>

#include "lob/engine.hpp"
#include "lob/types.hpp"

// Micro-benchmarks for the three hot engine operations, each measured in
// ISOLATION (no feed, no replay) so the number reflects one operation's cost and
// nothing else. These complement the end-to-end harnesses:
//   * throughput_bench / latency_bench replay a realistic mixed feed;
//   * the benchmarks here pin down the cost of a single op on a controlled book.
//
// The recurring problem with micro-benchmarking a stateful engine is that each
// op mutates the book: resting submits grow it, crossing submits and cancels
// drain it. We keep the measured book in a steady state by working in batches —
// rebuild the book under PauseTiming only once every few thousand iterations, so
// the (expensive, untimed) reset is amortized to nothing and every timed
// iteration sees a book of essentially the same shape.

namespace {

constexpr lob::Price kRestPrice = 10'000;
constexpr lob::Quantity kQty = 1;

// Rest `count` buy limits spread across a band of prices BELOW any ask, so none
// of them cross and every one comes to rest. Ids are 1..count. Returns the
// engine by unique_ptr so a benchmark can cheaply swap in a fresh one.
std::unique_ptr<lob::MatchingEngine> make_resting_book(std::uint64_t count) {
    auto engine = std::make_unique<lob::MatchingEngine>();  // null sink: no emission
    for (std::uint64_t i = 0; i < count; ++i) {
        // Spread across 64 price levels so cancel/insert pay a realistic
        // (non-degenerate) std::map lookup, not a single-level special case.
        const lob::Price price = kRestPrice - static_cast<lob::Price>(i % 64);
        engine->submit_limit(i + 1, lob::Side::Buy, price, kQty,
                             lob::TimeInForce::GTC);
    }
    return engine;
}

// Rest `count` sell orders ALL at one price, forming a single deep level that an
// incoming buyer can cross through order-by-order (FIFO). Ids are 1..count.
std::unique_ptr<lob::MatchingEngine> make_deep_ask_level(std::uint64_t count) {
    auto engine = std::make_unique<lob::MatchingEngine>();
    for (std::uint64_t i = 0; i < count; ++i) {
        engine->submit_limit(i + 1, lob::Side::Sell, kRestPrice, kQty,
                             lob::TimeInForce::GTC);
    }
    return engine;
}

}  // namespace

// (1) Submit a resting order: a buy limit with no opposing liquidity, so it goes
// straight onto the book (one map lookup + list append + index insert, no
// matching). The book is refilled from empty in batches to keep its depth — and
// thus the cost of the append — steady.
static void BM_SubmitResting(benchmark::State& state) {
    constexpr std::uint64_t kBatch = 1u << 14;  // 16384 submits per fresh book
    auto engine = std::make_unique<lob::MatchingEngine>();
    std::uint64_t id = 0;
    for (auto _ : state) {
        if (id >= kBatch) {
            state.PauseTiming();
            engine = std::make_unique<lob::MatchingEngine>();
            id = 0;
            state.ResumeTiming();
        }
        const lob::Price price = kRestPrice - static_cast<lob::Price>(id % 64);
        lob::OrderResult r =
            engine->submit_limit(id + 1, lob::Side::Buy, price, kQty,
                                 lob::TimeInForce::GTC);
        benchmark::DoNotOptimize(r);
        ++id;
    }
    state.SetItemsProcessed(state.iterations());
}
BENCHMARK(BM_SubmitResting);

// (2) Submit a fully-crossing order against a deep level: an IOC buy that fills
// completely by walking `kFill` resting orders off the front of one deep ask
// level. This exercises the matching loop (decrement + remove-front, repeated)
// plus the fills-vector allocation. The level is rebuilt in batches as it
// drains, so every timed cross sees the same depth ahead of it.
static void BM_SubmitCrossingDeep(benchmark::State& state) {
    constexpr std::uint64_t kDepth = 1u << 16;  // 65536 resting sell orders
    constexpr lob::Quantity kFill = 16;         // orders consumed per cross
    auto engine = make_deep_ask_level(kDepth);
    std::uint64_t remaining = kDepth;
    std::uint64_t aggr_id = kDepth + 1;  // never collides with a live resting id
    for (auto _ : state) {
        if (remaining < kFill) {
            state.PauseTiming();
            engine = make_deep_ask_level(kDepth);
            remaining = kDepth;
            state.ResumeTiming();
        }
        // Priced at the level so it crosses; IOC so any (unexpected) remainder
        // is discarded rather than left resting. With depth ahead it fully fills.
        lob::OrderResult r = engine->submit_limit(
            aggr_id++, lob::Side::Buy, kRestPrice, kFill, lob::TimeInForce::IOC);
        benchmark::DoNotOptimize(r);
        remaining -= kFill;
    }
    state.SetItemsProcessed(state.iterations());
    state.counters["fills/op"] = static_cast<double>(kFill);
}
BENCHMARK(BM_SubmitCrossingDeep);

// (3) Cancel a resting order: O(1) removal via the id index (detach node, fix
// the level aggregate, drop the level if it empties, erase the index entry). We
// pre-rest a batch of orders and cancel them one per iteration, rebuilding when
// the batch is exhausted.
static void BM_CancelResting(benchmark::State& state) {
    constexpr std::uint64_t kBatch = 1u << 14;  // 16384 cancellable orders
    auto engine = make_resting_book(kBatch);
    std::uint64_t next = 0;  // id-1 of the next order to cancel
    for (auto _ : state) {
        if (next >= kBatch) {
            state.PauseTiming();
            engine = make_resting_book(kBatch);
            next = 0;
            state.ResumeTiming();
        }
        bool ok = engine->cancel(next + 1);
        benchmark::DoNotOptimize(ok);
        ++next;
    }
    state.SetItemsProcessed(state.iterations());
}
BENCHMARK(BM_CancelResting);
