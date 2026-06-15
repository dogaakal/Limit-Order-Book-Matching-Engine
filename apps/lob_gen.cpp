#include <fstream>
#include <iostream>
#include <string>

#include "gen_args.hpp"
#include "lob/feed.hpp"
#include "lob/generator.hpp"

// lob_gen — write a synthetic CSV order feed to a file (or stdout).
//
//   lob_gen --events 1000000 --seed 7 data/feed_1m.csv
//   lob_gen --events 100000 -            # stream to stdout
//
// Deterministic: a given --seed (and the other knobs) always produces the same
// feed, so benchmarks built on it are reproducible. See gen_args.hpp for the
// full flag list and lob::GenConfig for what each knob does.
int main(int argc, char** argv) {
    lob::GenConfig cfg;
    std::string out_path;
    if (!lob::cli::parse_gen_args(argc, argv, 1, "lob_gen", cfg, out_path)) {
        return 2;
    }

    const std::vector<lob::FeedEvent> events = lob::generate_feed(cfg);

    if (out_path == "-") {
        lob::write_feed(events, std::cout);
    } else {
        std::ofstream out(out_path, std::ios::binary | std::ios::trunc);
        if (!out) {
            std::cerr << "lob_gen: cannot open output file: " << out_path << "\n";
            return 1;
        }
        lob::write_feed(events, out);
        std::cerr << "lob_gen: wrote " << events.size() << " events to "
                  << out_path << " (seed " << cfg.seed << ")\n";
    }
    return 0;
}
