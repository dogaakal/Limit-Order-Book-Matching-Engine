#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iomanip>
#include <ostream>
#include <string>
#include <vector>

#if defined(__APPLE__)
#include <sys/sysctl.h>
#elif defined(__linux__)
#include <fstream>
#include <sstream>
#endif

// Shared helpers for the hand-rolled benchmark harnesses (throughput_bench and
// latency_bench). Header-only and bench-local: it stays out of the core library,
// which carries no benchmarking or platform-probing code.
//
// Two jobs:
//   1. Self-describe the run. A benchmark number is only meaningful next to the
//      machine and compiler that produced it, so every harness prints a one-line
//      provenance banner (CPU, compiler, build flags) above its numbers. The
//      flags string is injected at compile time by CMake (LOB_BENCH_FLAGS); the
//      compiler id and CPU brand are read from predefined macros and the OS.
//   2. Turn a vector of per-operation latencies (nanoseconds) into a percentile
//      summary and print it as a clean fixed-width table.

namespace lob::bench {

// A human-readable compiler identifier, resolved from predefined macros at
// compile time. Clang is checked before GCC because Clang also defines __GNUC__.
inline std::string compiler_id() {
#if defined(__clang__)
    return "Clang " + std::string(__clang_version__);
#elif defined(__GNUC__)
    return "GCC " + std::to_string(__GNUC__) + "." +
           std::to_string(__GNUC_MINOR__) + "." +
           std::to_string(__GNUC_PATCHLEVEL__);
#elif defined(_MSC_VER)
    return "MSVC " + std::to_string(_MSC_VER);
#else
    return "unknown compiler";
#endif
}

// The CMake-configured optimization flags this binary was built with, so the
// printed numbers carry the exact recipe that produced them. Falls back to a
// placeholder if the define was not supplied.
inline std::string build_flags() {
#ifdef LOB_BENCH_FLAGS
    return LOB_BENCH_FLAGS;
#else
    return "(unknown — LOB_BENCH_FLAGS not defined)";
#endif
}

// The CPU's marketing brand string, queried from the OS at runtime. Returns
// "unknown CPU" on platforms we do not probe. Kept best-effort: provenance only,
// never on a timed path.
inline std::string cpu_brand() {
#if defined(__APPLE__)
    char buf[256] = {0};
    std::size_t len = sizeof(buf);
    if (sysctlbyname("machdep.cpu.brand_string", buf, &len, nullptr, 0) == 0) {
        return std::string(buf);
    }
    return "unknown CPU";
#elif defined(__linux__)
    std::ifstream cpuinfo("/proc/cpuinfo");
    std::string line;
    while (std::getline(cpuinfo, line)) {
        if (line.rfind("model name", 0) == 0) {
            const auto colon = line.find(':');
            if (colon != std::string::npos) {
                std::string v = line.substr(colon + 1);
                const auto start = v.find_first_not_of(" \t");
                return start == std::string::npos ? v : v.substr(start);
            }
        }
    }
    return "unknown CPU";
#else
    return "unknown CPU";
#endif
}

// Print the provenance banner shared by every harness: what ran, on what, built
// how. `title` names the specific benchmark.
inline void print_banner(std::ostream& os, const std::string& title) {
    os << "================================================================\n"
       << title << "\n"
       << "================================================================\n"
       << "  CPU      : " << cpu_brand() << "\n"
       << "  Compiler : " << compiler_id() << "\n"
       << "  Flags    : " << build_flags() << "\n";
}

// Percentile summary of a latency sample, all in nanoseconds. Computed from an
// already-sorted vector so the cost of sorting is paid once by the caller and
// stays out of any timed region.
struct LatencyStats {
    std::uint64_t count = 0;
    double        mean = 0.0;
    std::uint64_t p50 = 0;
    std::uint64_t p90 = 0;
    std::uint64_t p99 = 0;
    std::uint64_t p999 = 0;  // p99.9
    std::uint64_t max = 0;
};

// Nearest-rank percentile of an ascending-sorted vector: p in [0,1]. Returns 0
// for an empty sample. Index clamps to the last element so p=1.0 maps to max.
inline std::uint64_t percentile(const std::vector<std::uint64_t>& sorted,
                                double p) {
    if (sorted.empty()) return 0;
    const double rank = p * static_cast<double>(sorted.size() - 1);
    const std::size_t idx = static_cast<std::size_t>(std::llround(rank));
    return sorted[std::min(idx, sorted.size() - 1)];
}

// Reduce an ascending-sorted latency sample to its percentile summary.
inline LatencyStats summarize(const std::vector<std::uint64_t>& sorted) {
    LatencyStats s;
    s.count = sorted.size();
    if (sorted.empty()) return s;

    // Sum in long double to keep the mean honest across millions of samples.
    long double total = 0.0L;
    for (std::uint64_t v : sorted) total += static_cast<long double>(v);
    s.mean = static_cast<double>(total / static_cast<long double>(sorted.size()));

    s.p50 = percentile(sorted, 0.50);
    s.p90 = percentile(sorted, 0.90);
    s.p99 = percentile(sorted, 0.99);
    s.p999 = percentile(sorted, 0.999);
    s.max = sorted.back();
    return s;
}

// Print a one-line stats row under a shared header (see print_stats_header).
inline void print_stats_row(std::ostream& os, const std::string& label,
                            const LatencyStats& s) {
    os << "  " << std::left << std::setw(12) << label << std::right
       << std::setw(10) << s.count << std::setw(10)
       << static_cast<std::uint64_t>(s.mean + 0.5) << std::setw(9) << s.p50
       << std::setw(9) << s.p90 << std::setw(9) << s.p99 << std::setw(10)
       << s.p999 << std::setw(11) << s.max << "\n";
}

// The column header matching print_stats_row. All latency columns are ns.
inline void print_stats_header(std::ostream& os) {
    os << "  " << std::left << std::setw(12) << "bucket" << std::right
       << std::setw(10) << "count" << std::setw(10) << "mean" << std::setw(9)
       << "p50" << std::setw(9) << "p90" << std::setw(9) << "p99"
       << std::setw(10) << "p99.9" << std::setw(11) << "max" << "\n"
       << "  " << std::left << std::setw(12) << "" << std::right
       << std::setw(10) << "" << std::setw(10) << "(ns)" << std::setw(9)
       << "(ns)" << std::setw(9) << "(ns)" << std::setw(9) << "(ns)"
       << std::setw(10) << "(ns)" << std::setw(11) << "(ns)" << "\n";
}

}  // namespace lob::bench
