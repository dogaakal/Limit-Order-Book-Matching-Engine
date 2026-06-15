#pragma once

#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>
#include <string_view>

#include "lob/generator.hpp"

// Shared command-line parsing for the generator, used by both the dedicated
// lob_gen tool and `lob_cli gen`, so the two stay in lock-step. Header-only and
// app-local: it deliberately lives in apps/ rather than the core library, which
// stays free of argv handling.

namespace lob::cli {

// Print the generator flags to `os`.
inline void print_gen_usage(std::ostream& os, std::string_view prog) {
    os << "usage: " << prog << " [options] <output.csv>\n"
       << "  generate a synthetic CSV order feed (use '-' for stdout)\n\n"
       << "options:\n"
       << "  --events N        number of events to emit (default 100000)\n"
       << "  --seed S          RNG seed for reproducible feeds (default 1)\n"
       << "  --mid P           starting mid price in ticks (default 10000)\n"
       << "  --spread T        resting bid/ask gap in ticks (default 4)\n"
       << "  --depth T         passive order depth past the spread (default 12)\n"
       << "  --min-qty Q       smallest order size (default 1)\n"
       << "  --max-qty Q       largest order size (default 100)\n"
       << "  --market-frac F   fraction of new orders that are market (default 0.07)\n"
       << "  --cancel-frac F   fraction of events that cancel a live id (default 0.22)\n"
       << "  --modify-frac F   fraction of events that modify a live id (default 0.06)\n"
       << "  -h, --help        show this help\n";
}

// Parse generator flags from argv[start_index .. argc). On success fills `cfg`
// and `out_path` and returns true. On a bad flag or missing output path it
// prints an error + usage to std::cerr and returns false. `--help` prints usage
// to std::cout and exits the process with status 0.
inline bool parse_gen_args(int argc, char** argv, int start_index,
                           std::string_view prog, GenConfig& cfg,
                           std::string& out_path) {
    auto need_value = [&](int& i) -> const char* {
        if (i + 1 >= argc) {
            std::cerr << prog << ": missing value for " << argv[i] << "\n";
            return nullptr;
        }
        return argv[++i];
    };

    bool have_path = false;
    for (int i = start_index; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "-h" || arg == "--help") {
            print_gen_usage(std::cout, prog);
            std::exit(0);
        } else if (arg == "--events") {
            const char* v = need_value(i);
            if (!v) return false;
            cfg.num_events = std::strtoull(v, nullptr, 10);
        } else if (arg == "--seed") {
            const char* v = need_value(i);
            if (!v) return false;
            cfg.seed = std::strtoull(v, nullptr, 10);
        } else if (arg == "--mid") {
            const char* v = need_value(i);
            if (!v) return false;
            cfg.initial_mid = std::strtoll(v, nullptr, 10);
        } else if (arg == "--spread") {
            const char* v = need_value(i);
            if (!v) return false;
            cfg.spread = std::strtoll(v, nullptr, 10);
        } else if (arg == "--depth") {
            const char* v = need_value(i);
            if (!v) return false;
            cfg.depth = std::strtoll(v, nullptr, 10);
        } else if (arg == "--min-qty") {
            const char* v = need_value(i);
            if (!v) return false;
            cfg.min_qty = std::strtoull(v, nullptr, 10);
        } else if (arg == "--max-qty") {
            const char* v = need_value(i);
            if (!v) return false;
            cfg.max_qty = std::strtoull(v, nullptr, 10);
        } else if (arg == "--market-frac") {
            const char* v = need_value(i);
            if (!v) return false;
            cfg.market_frac = std::strtod(v, nullptr);
        } else if (arg == "--cancel-frac") {
            const char* v = need_value(i);
            if (!v) return false;
            cfg.cancel_frac = std::strtod(v, nullptr);
        } else if (arg == "--modify-frac") {
            const char* v = need_value(i);
            if (!v) return false;
            cfg.modify_frac = std::strtod(v, nullptr);
        } else if (!arg.empty() && arg.front() == '-' && arg != "-") {
            std::cerr << prog << ": unknown option " << arg << "\n";
            print_gen_usage(std::cerr, prog);
            return false;
        } else {
            out_path = std::string(arg);
            have_path = true;
        }
    }

    if (!have_path) {
        std::cerr << prog << ": missing output path (use '-' for stdout)\n";
        print_gen_usage(std::cerr, prog);
        return false;
    }
    return true;
}

}  // namespace lob::cli
