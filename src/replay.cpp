#include "lob/replay.hpp"

#include "lob/types.hpp"

// Implementation of the replay driver. Kept tiny and allocation-free on its own
// account: the only work per event is the engine call plus a walk over the
// returned fills to tally trades and volume.

namespace lob {

namespace {

// Fold one submission's fills into the running totals.
void tally(const OrderResult& result, ReplayStats& stats) {
    for (const Trade& t : result.fills) {
        ++stats.trades;
        stats.total_volume += t.quantity;
    }
}

}  // namespace

ReplayStats replay(const std::vector<FeedEvent>& events, MatchingEngine& engine) {
    ReplayStats stats;
    for (const FeedEvent& ev : events) {
        switch (ev.action) {
            case FeedAction::New:
                if (ev.type == OrderType::Market) {
                    tally(engine.submit_market(ev.order_id, ev.side, ev.qty), stats);
                } else {
                    tally(engine.submit_limit(ev.order_id, ev.side, ev.price,
                                              ev.qty, ev.tif),
                          stats);
                }
                break;
            case FeedAction::Cancel:
                engine.cancel(ev.order_id);
                break;
            case FeedAction::Modify:
                tally(engine.modify(ev.order_id, ev.price, ev.qty), stats);
                break;
        }
        ++stats.events_processed;
    }

    stats.best_bid = engine.book().best_bid();
    stats.best_ask = engine.book().best_ask();
    return stats;
}

}  // namespace lob
