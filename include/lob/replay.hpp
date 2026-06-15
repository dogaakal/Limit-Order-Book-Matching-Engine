#pragma once

#include <cstdint>
#include <optional>
#include <vector>

#include "lob/engine.hpp"
#include "lob/feed.hpp"
#include "lob/types.hpp"

// The replay driver: apply a preloaded vector<FeedEvent> to a MatchingEngine in
// arrival order. This is the single function the benchmark times, so it does no
// file I/O, no allocation of its own beyond the engine's, and no per-event
// branching beyond dispatching on the action.
//
// The engine passed in decides observation cost: attach a NullSink (or, cheaper
// still, leave the default null sink) for a pure throughput run; attach a
// RecordingSink to capture the event stream off the hot path. The driver itself
// reads trade counts straight from each OrderResult, so it gathers summary stats
// without needing a sink at all.

namespace lob {

// Aggregate result of replaying a feed: enough to print a summary and to pin a
// deterministic trade count in tests, without recording every event.
struct ReplayStats {
    std::uint64_t events_processed = 0;  // feed rows applied
    std::uint64_t trades = 0;            // individual executions printed
    std::uint64_t total_volume = 0;      // summed quantity across all trades
    std::optional<Price> best_bid;       // top of book after the last event
    std::optional<Price> best_ask;
};

// Apply every event in `events` to `engine`, in order, and return summary stats.
// New rows submit a limit or market order; Cancel rows cancel by id; Modify rows
// re-price/re-size by id. Cancels of an already-departed id and modifies of an
// unknown id are harmless no-ops (the engine reports them as such), so a feed
// generated without knowledge of live book state replays cleanly.
ReplayStats replay(const std::vector<FeedEvent>& events, MatchingEngine& engine);

}  // namespace lob
