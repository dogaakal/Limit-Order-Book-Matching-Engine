#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <vector>

#include "bench_common.hpp"
#include "lob/engine.hpp"
#include "lob/events.hpp"
#include "lob/feed.hpp"
#include "lob/generator.hpp"
#include "lob/replay.hpp"

// Measurement A: END-TO-END THROUGHPUT (orders/sec).
//
// We replay a large, fully in-memory synthetic feed through the engine and time
// only the replay. The feed is generated once up front and NOT timed, so neither
// generation nor any file I/O contaminates the number. A NullSink is attached so
// every emission path is exercised (a real venue has an observer) but discards
// its argument: we measure the matching engine, not output formatting.
//
// Method:
//   * Generate N events (untimed).
//   * Warm up by replaying the whole feed once on a throwaway engine (untimed),
//     so instruction/data caches and branch predictors are hot before we time.
//   * Time several full replays with steady_clock, each from a fresh (empty-book)
//     engine. We report the BEST run (peak throughput, least disturbed by the OS
//     scheduler) and the MEDIAN, plus the trade count as a determinism anchor.
//
// steady_clock is deliberate: it is monotonic, portable, and on Apple silicon /
// ARM there is no rdtscp, so a cycle-counter path would not be portable anyway.
// We time the whole replay (millions of ns), so clock resolution is a non-issue
// here; the per-operation harness (latency_bench) is where timer quality matters.

namespace {

using Clock = std::chrono::steady_clock;

// One timed replay from an empty book. Returns elapsed nanoseconds; writes the
// trade count out so the caller can confirm every run did identical work.
std::uint64_t time_one_replay(const std::vector<lob::FeedEvent>& events,
                              std::uint64_t& trades_out) {
    lob::NullSink sink;
    lob::MatchingEngine engine(&sink);

    const auto t0 = Clock::now();
    const lob::ReplayStats stats = lob::replay(events, engine);
    const auto t1 = Clock::now();

    trades_out = stats.trades;
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count());
}

}  // namespace

int main(int argc, char** argv) {
    // Args: [num_events] [seed] [repetitions]. Defaults chosen so a single run
    // is large enough to dominate clock jitter yet finishes in well under a
    // second on a modern core.
    std::uint64_t num_events = 1'000'000;
    std::uint64_t seed = 1;
    int reps = 7;
    if (argc > 1) num_events = std::strtoull(argv[1], nullptr, 10);
    if (argc > 2) seed = std::strtoull(argv[2], nullptr, 10);
    if (argc > 3) reps = std::atoi(argv[3]);
    if (reps < 1) reps = 1;

    lob::bench::print_banner(std::cout, "THROUGHPUT — end-to-end feed replay");

    // ---- Untimed: build the in-memory feed. ----
    lob::GenConfig cfg;
    cfg.num_events = num_events;
    cfg.seed = seed;
    const std::vector<lob::FeedEvent> events = lob::generate_feed(cfg);

    std::cout << "  Feed     : " << events.size() << " events (seed " << seed
              << ")\n"
              << "  Sink     : NullSink (engine measured, output discarded)\n"
              << "  Reps     : " << reps << " timed (best + median reported)\n"
              << "----------------------------------------------------------------\n";

    // ---- Untimed: warm caches/branch predictors with one full replay. ----
    std::uint64_t warm_trades = 0;
    time_one_replay(events, warm_trades);

    // ---- Timed: several full replays from a fresh engine each time. ----
    std::vector<std::uint64_t> elapsed_ns;
    elapsed_ns.reserve(static_cast<std::size_t>(reps));
    std::uint64_t trades = 0;
    for (int i = 0; i < reps; ++i) {
        std::uint64_t t = 0;
        elapsed_ns.push_back(time_one_replay(events, t));
        trades = t;  // identical every rep (deterministic feed + empty book)
    }

    std::sort(elapsed_ns.begin(), elapsed_ns.end());
    const std::uint64_t best_ns = elapsed_ns.front();
    const std::uint64_t median_ns = elapsed_ns[elapsed_ns.size() / 2];

    const double n = static_cast<double>(events.size());
    auto eps = [n](std::uint64_t ns) { return n / (static_cast<double>(ns) / 1e9); };
    auto ns_per = [n](std::uint64_t ns) { return static_cast<double>(ns) / n; };

    std::cout << std::fixed;
    std::cout << "  trades replayed     : " << trades << "\n";
    std::cout << std::setprecision(2);
    std::cout << "  best   : " << std::setw(12) << ns_per(best_ns) << " ns/event   "
              << std::setprecision(3) << eps(best_ns) / 1e6 << " M events/sec\n";
    std::cout << std::setprecision(2);
    std::cout << "  median : " << std::setw(12) << ns_per(median_ns)
              << " ns/event   " << std::setprecision(3) << eps(median_ns) / 1e6
              << " M events/sec\n";
    std::cout << "================================================================\n";
    return 0;
}
