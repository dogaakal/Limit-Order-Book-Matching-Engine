#include <benchmark/benchmark.h>

#include "lob/version.hpp"

// Placeholder market-data replay benchmark. This will eventually stream sample
// data from data/ through the matching engine. For now it just exercises the
// benchmark harness so the bench target builds and runs end to end.
static void BM_VersionCode(benchmark::State& state) {
    for (auto _ : state) {
        int code = lob::version_major * 10000 + lob::version_minor * 100 +
                   lob::version_patch;
        benchmark::DoNotOptimize(code);
    }
}
BENCHMARK(BM_VersionCode);

BENCHMARK_MAIN();
