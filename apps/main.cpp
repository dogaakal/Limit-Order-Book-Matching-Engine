#include <fstream>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

#include "gen_args.hpp"
#include "lob/engine.hpp"
#include "lob/events.hpp"
#include "lob/feed.hpp"
#include "lob/generator.hpp"
#include "lob/replay.hpp"
#include "lob/version.hpp"

// lob_cli — driver for the Limit Order Book Matching Engine.
//
//   lob_cli gen    [options] <out.csv>   generate a synthetic feed
//   lob_cli replay <feed.csv>            replay a feed and print summary stats
//
// `gen` shares its flags with the standalone lob_gen tool (see gen_args.hpp).
// `replay` loads the whole feed into memory, applies it to a fresh engine with a
// NullSink, and prints what happened.

namespace {

void print_top_usage(std::ostream& os) {
    os << "lob_cli — Limit Order Book Matching Engine v" << lob::version_major
       << '.' << lob::version_minor << '.' << lob::version_patch << "\n\n"
       << "usage:\n"
       << "  lob_cli gen    [options] <out.csv>   generate a synthetic feed\n"
       << "  lob_cli replay <feed.csv>            replay a feed, print stats\n\n"
       << "run 'lob_cli gen --help' for generator options\n";
}

int run_gen(int argc, char** argv) {
    lob::GenConfig cfg;
    std::string out_path;
    if (!lob::cli::parse_gen_args(argc, argv, 2, "lob_cli gen", cfg, out_path)) {
        return 2;
    }

    const std::vector<lob::FeedEvent> events = lob::generate_feed(cfg);
    if (out_path == "-") {
        lob::write_feed(events, std::cout);
    } else {
        std::ofstream out(out_path, std::ios::binary | std::ios::trunc);
        if (!out) {
            std::cerr << "lob_cli: cannot open output file: " << out_path << "\n";
            return 1;
        }
        lob::write_feed(events, out);
        std::cerr << "lob_cli: wrote " << events.size() << " events to "
                  << out_path << " (seed " << cfg.seed << ")\n";
    }
    return 0;
}

void print_price(std::ostream& os, const std::optional<lob::Price>& p) {
    if (p.has_value()) {
        os << *p;
    } else {
        os << "(none)";
    }
}

int run_replay(int argc, char** argv) {
    if (argc < 3) {
        std::cerr << "lob_cli replay: missing feed path\n";
        return 2;
    }
    const std::string path = argv[2];

    std::vector<lob::FeedEvent> events;
    try {
        events = lob::load_feed_file(path);
    } catch (const std::exception& e) {
        std::cerr << "lob_cli replay: " << e.what() << "\n";
        return 1;
    }

    // The benchmark's timed path: a fresh engine with a NullSink (no observation
    // cost) replays the preloaded events.
    lob::NullSink sink;
    lob::MatchingEngine engine(&sink);
    const lob::ReplayStats stats = lob::replay(events, engine);

    std::cout << "replayed " << path << "\n"
              << "  events processed : " << stats.events_processed << "\n"
              << "  trades generated : " << stats.trades << "\n"
              << "  total volume     : " << stats.total_volume << "\n";
    std::cout << "  final best bid   : ";
    print_price(std::cout, stats.best_bid);
    std::cout << "\n  final best ask   : ";
    print_price(std::cout, stats.best_ask);
    std::cout << "\n";
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        print_top_usage(std::cout);
        return 0;
    }

    const std::string_view cmd = argv[1];
    if (cmd == "gen") {
        return run_gen(argc, argv);
    }
    if (cmd == "replay") {
        return run_replay(argc, argv);
    }
    if (cmd == "-h" || cmd == "--help" || cmd == "help") {
        print_top_usage(std::cout);
        return 0;
    }

    std::cerr << "lob_cli: unknown command '" << cmd << "'\n\n";
    print_top_usage(std::cerr);
    return 2;
}
