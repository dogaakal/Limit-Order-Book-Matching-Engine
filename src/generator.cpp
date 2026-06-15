#include "lob/generator.hpp"

#include <algorithm>
#include <cstdint>
#include <random>
#include <vector>

#include "lob/types.hpp"

// Implementation of the synthetic feed generator declared in generator.hpp.
//
// Determinism note: we drive everything from a single std::mt19937_64 and derive
// integers / unit floats from its raw output with our OWN helpers rather than
// std::uniform_*_distribution, whose results are implementation-defined and so
// would make a feed non-reproducible across standard libraries. mt19937_64's
// sequence IS specified by the standard, so seed + these helpers pin the feed
// exactly on any platform.

namespace lob {

namespace {

// A unit double in [0, 1) from the engine's top 53 bits — fully determined by
// the engine state, unlike std::uniform_real_distribution.
double unit(std::mt19937_64& rng) {
    return static_cast<double>(rng() >> 11) * (1.0 / 9007199254740992.0);
}

// An integer uniformly in [lo, hi] via modulo. Slightly biased for huge ranges,
// but the ranges here (sizes, depths) are tiny, and it is exactly reproducible.
std::uint64_t range_u64(std::mt19937_64& rng, std::uint64_t lo, std::uint64_t hi) {
    if (hi <= lo) {
        return lo;
    }
    return lo + rng() % (hi - lo + 1);
}

}  // namespace

std::vector<FeedEvent> generate_feed(const GenConfig& cfg) {
    std::mt19937_64 rng(cfg.seed);

    std::vector<FeedEvent> events;
    events.reserve(cfg.num_events);

    // Ids issued as resting GTC limits and not yet cancelled, paired with their
    // side so a later modify can re-price on the correct side. Swap-removed on
    // cancel; the order they appear in is irrelevant since we pick at random.
    struct Live {
        OrderId id;
        Side side;
    };
    std::vector<Live> live;

    OrderId next_id = 1;
    Price mid = cfg.initial_mid;

    // Keep the mid high enough that the deepest passive order still prices above
    // min_price, so we never have to clamp away the book's shape.
    const Price mid_floor = cfg.min_price + cfg.spread + cfg.depth + 1;

    const double churn_frac = cfg.cancel_frac + cfg.modify_frac;

    for (std::uint64_t i = 0; i < cfg.num_events; ++i) {
        FeedEvent ev;
        ev.seq = i + 1;

        // Random-walk the mid one step.
        if (cfg.mid_vol > 0) {
            const Price step =
                static_cast<Price>(range_u64(rng, 0, 2 * static_cast<std::uint64_t>(cfg.mid_vol))) -
                cfg.mid_vol;
            mid = std::max(mid + step, mid_floor);
        }

        const double roll = unit(rng);
        const bool can_churn = !live.empty();

        if (can_churn && roll < cfg.cancel_frac) {
            // ---- Cancel a random live id ----
            const std::size_t k =
                static_cast<std::size_t>(range_u64(rng, 0, live.size() - 1));
            ev.action = FeedAction::Cancel;
            ev.order_id = live[k].id;
            ev.side = live[k].side;  // placeholder column; replay ignores it
            ev.type = OrderType::Limit;
            ev.price = 0;
            ev.qty = 0;
            ev.tif = TimeInForce::GTC;
            live[k] = live.back();
            live.pop_back();
        } else if (can_churn && roll < churn_frac) {
            // ---- Modify a random live id to a fresh passive price/size ----
            const std::size_t k =
                static_cast<std::size_t>(range_u64(rng, 0, live.size() - 1));
            const Live& target = live[k];
            const Quantity new_qty = range_u64(rng, cfg.min_qty, cfg.max_qty);
            const Price off = cfg.spread / 2 +
                              static_cast<Price>(range_u64(rng, 0, static_cast<std::uint64_t>(cfg.depth)));
            const Price new_price = (target.side == Side::Buy) ? (mid - off) : (mid + off);

            ev.action = FeedAction::Modify;
            ev.order_id = target.id;
            ev.side = target.side;  // placeholder column; replay ignores it
            ev.type = OrderType::Limit;
            ev.price = std::max(new_price, cfg.min_price);
            ev.qty = new_qty;
            ev.tif = TimeInForce::GTC;
            // The id stays live (a passive modify keeps it resting).
        } else {
            // ---- New order ----
            ev.action = FeedAction::New;
            ev.order_id = next_id++;
            ev.side = (rng() & 1) ? Side::Buy : Side::Sell;
            ev.qty = range_u64(rng, cfg.min_qty, cfg.max_qty);

            const bool is_market = unit(rng) < cfg.market_frac;
            if (is_market) {
                ev.type = OrderType::Market;
                ev.price = 0;
                ev.tif = TimeInForce::GTC;  // placeholder; market carries no tif
                // Market orders never rest, so they are not tracked as live.
            } else {
                ev.type = OrderType::Limit;
                const bool marketable = unit(rng) < cfg.marketable_frac;
                const Price half = cfg.spread / 2;
                const Price off = static_cast<Price>(range_u64(rng, 0, static_cast<std::uint64_t>(cfg.depth)));
                Price price;
                if (marketable) {
                    // Price through the spread so it crosses immediately.
                    price = (ev.side == Side::Buy) ? (mid + half + off)
                                                   : (mid - half - off);
                } else {
                    // Rest passively on its own side, away from the mid.
                    price = (ev.side == Side::Buy) ? (mid - half - off)
                                                   : (mid + half + off);
                }
                ev.price = std::max(price, cfg.min_price);

                // Time-in-force: a few aggressive IOC/FOK, the rest plain GTC.
                const double tif_roll = unit(rng);
                if (tif_roll < cfg.fok_frac) {
                    ev.tif = TimeInForce::FOK;
                } else if (tif_roll < cfg.fok_frac + cfg.ioc_frac) {
                    ev.tif = TimeInForce::IOC;
                } else {
                    ev.tif = TimeInForce::GTC;
                }

                // Only plain passive GTC limits reliably rest, so only those are
                // tracked for future cancel/modify targeting.
                if (ev.tif == TimeInForce::GTC && !marketable) {
                    live.push_back({ev.order_id, ev.side});
                }
            }
        }

        events.push_back(ev);
    }

    return events;
}

}  // namespace lob
