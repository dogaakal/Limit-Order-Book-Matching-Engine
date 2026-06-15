#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <vector>

#include "bench_common.hpp"
#include "lob/engine.hpp"
#include "lob/events.hpp"
#include "lob/feed.hpp"
#include "lob/generator.hpp"
#include "lob/types.hpp"

// Measurement B: PER-OPERATION LATENCY DISTRIBUTION.
//
// Throughput tells you the average cost; the distribution tells you the tail,
// which is what actually matters for a matching engine. We replay a synthetic
// feed and time EACH order submission individually with steady_clock, bucketing
// the nanosecond cost by whether the order matched.
//
// Two buckets, because their cost profiles genuinely differ:
//   * PASSIVE  — the order rested (produced no fills): one map insert / list
//                append. The common, cheap case.
//   * AGGRESSIVE — the order crossed (produced at least one fill): a walk over
//                  one or more resting orders, each a decrement-and-maybe-remove,
//                  plus the allocation of the fills vector. The expensive case,
//                  and the one whose tail we most want to see.
//
// Allocation discipline: both latency vectors are reserved to the feed size up
// front, so no push_back inside the timed loop ever reallocates. The only
// allocation we cannot avoid is the engine's own OrderResult::fills vector — that
// is a real, honest cost of an aggressive submit and belongs inside the timing.
//
// Cancels and modifies in the feed are applied but NOT timed: they exist to
// churn the book into a realistic resting state (so passive orders land among
// real depth and aggressive orders cross real liquidity), and cancel has its own
// isolated micro-benchmark. We time New submits only, as the task asks.
//
// Timer choice: steady_clock, for the same portability reason as throughput
// (Apple silicon / ARM has no rdtscp). On this platform steady_clock is backed
// by mach_absolute_time with nanosecond resolution, fine for individual matching
// operations whose cost is tens to hundreds of ns. If you port this to x86 and
// want sub-ns resolution, swap in rdtscp here and calibrate the tick->ns factor
// once outside the loop — but keep steady_clock as the portable default.

namespace {

using Clock = std::chrono::steady_clock;

inline std::uint64_t ns_since(Clock::time_point t0, Clock::time_point t1) {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count());
}

}  // namespace

int main(int argc, char** argv) {
    // Args: [num_events] [seed]. 500k events gives a passive/aggressive split
    // each large enough for a meaningful p99.9 (1 sample per 1000).
    std::uint64_t num_events = 500'000;
    std::uint64_t seed = 1;
    if (argc > 1) num_events = std::strtoull(argv[1], nullptr, 10);
    if (argc > 2) seed = std::strtoull(argv[2], nullptr, 10);

    lob::bench::print_banner(std::cout, "LATENCY — per-submit distribution");

    // ---- Untimed: build the in-memory feed. ----
    lob::GenConfig cfg;
    cfg.num_events = num_events;
    cfg.seed = seed;
    const std::vector<lob::FeedEvent> events = lob::generate_feed(cfg);

    // ---- Pre-size the sample buffers (no allocation in the timed region). ----
    // Worst case every event is a New of one kind, so reserving the full feed
    // size per bucket guarantees push_back never reallocates.
    std::vector<std::uint64_t> passive_ns;
    std::vector<std::uint64_t> aggressive_ns;
    passive_ns.reserve(events.size());
    aggressive_ns.reserve(events.size());

    std::cout << "  Feed     : " << events.size() << " events (seed " << seed
              << ")\n"
              << "  Timed    : New submits only (cancels/modifies churn the book)\n"
              << "  Sink     : NullSink\n"
              << "----------------------------------------------------------------\n";

    // ---- Untimed: warm caches/branch predictors with one full replay. ----
    {
        lob::NullSink sink;
        lob::MatchingEngine warm(&sink);
        for (const lob::FeedEvent& ev : events) {
            switch (ev.action) {
                case lob::FeedAction::New:
                    if (ev.type == lob::OrderType::Market) {
                        warm.submit_market(ev.order_id, ev.side, ev.qty);
                    } else {
                        warm.submit_limit(ev.order_id, ev.side, ev.price, ev.qty,
                                          ev.tif);
                    }
                    break;
                case lob::FeedAction::Cancel:
                    warm.cancel(ev.order_id);
                    break;
                case lob::FeedAction::Modify:
                    warm.modify(ev.order_id, ev.price, ev.qty);
                    break;
            }
        }
    }

    // ---- Timed: replay again, timing each New submit individually. ----
    lob::NullSink sink;
    lob::MatchingEngine engine(&sink);
    for (const lob::FeedEvent& ev : events) {
        switch (ev.action) {
            case lob::FeedAction::New: {
                const auto t0 = Clock::now();
                const lob::OrderResult r =
                    (ev.type == lob::OrderType::Market)
                        ? engine.submit_market(ev.order_id, ev.side, ev.qty)
                        : engine.submit_limit(ev.order_id, ev.side, ev.price,
                                              ev.qty, ev.tif);
                const auto t1 = Clock::now();
                // Classify by what the order did: any fill => it crossed
                // (aggressive); none => it rested or was a no-liquidity reject
                // (passive). The handful of rejects are a rounding error in the
                // passive tail and are noted here for honesty.
                if (r.fills.empty()) {
                    passive_ns.push_back(ns_since(t0, t1));
                } else {
                    aggressive_ns.push_back(ns_since(t0, t1));
                }
                break;
            }
            case lob::FeedAction::Cancel:
                engine.cancel(ev.order_id);  // untimed: book churn only
                break;
            case lob::FeedAction::Modify:
                engine.modify(ev.order_id, ev.price, ev.qty);  // untimed
                break;
        }
    }

    // ---- Post-run: sort, summarize, print. Sorting is outside the timing. ----
    std::sort(passive_ns.begin(), passive_ns.end());
    std::sort(aggressive_ns.begin(), aggressive_ns.end());

    // A combined view over all timed submits, for a single headline number.
    std::vector<std::uint64_t> all_ns;
    all_ns.reserve(passive_ns.size() + aggressive_ns.size());
    all_ns.insert(all_ns.end(), passive_ns.begin(), passive_ns.end());
    all_ns.insert(all_ns.end(), aggressive_ns.begin(), aggressive_ns.end());
    std::sort(all_ns.begin(), all_ns.end());

    lob::bench::print_stats_header(std::cout);
    lob::bench::print_stats_row(std::cout, "passive", lob::bench::summarize(passive_ns));
    lob::bench::print_stats_row(std::cout, "aggressive",
                                lob::bench::summarize(aggressive_ns));
    lob::bench::print_stats_row(std::cout, "all", lob::bench::summarize(all_ns));
    std::cout << "================================================================\n";
    return 0;
}
