#include <benchmark/benchmark.h>

#include <vector>

#include "lob/engine.hpp"
#include "lob/events.hpp"
#include "lob/feed.hpp"
#include "lob/generator.hpp"
#include "lob/replay.hpp"

// Market-data replay benchmark. A synthetic feed is generated ONCE, outside the
// timed loop (so no generation or file I/O is measured), then replayed through a
// fresh engine on each iteration. replay() — the same function the CLI uses — is
// exactly what we time, end to end over the whole event vector.
//
// The engine carries no sink (the cheapest path: a single null check gates all
// emission), so this measures pure matching throughput. The reported items/s is
// events replayed per second.
static void BM_Replay(benchmark::State& state) {
    lob::GenConfig cfg;
    cfg.num_events = static_cast<std::uint64_t>(state.range(0));
    cfg.seed = 1;
    const std::vector<lob::FeedEvent> events = lob::generate_feed(cfg);

    std::uint64_t trades = 0;
    for (auto _ : state) {
        // A fresh engine each iteration so we replay from an empty book; this
        // construction is cheap relative to replaying the whole feed.
        lob::MatchingEngine engine;
        const lob::ReplayStats stats = lob::replay(events, engine);
        trades = stats.trades;
        benchmark::DoNotOptimize(trades);
        benchmark::ClobberMemory();
    }

    state.SetItemsProcessed(static_cast<std::int64_t>(state.iterations()) *
                            static_cast<std::int64_t>(events.size()));
    state.counters["trades"] = static_cast<double>(trades);
}
BENCHMARK(BM_Replay)->Arg(100'000)->Arg(1'000'000)->Unit(benchmark::kMillisecond);

BENCHMARK_MAIN();
