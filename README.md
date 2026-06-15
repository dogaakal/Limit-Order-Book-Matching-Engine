# Limit Order Book Matching Engine

A high-performance limit order book (LOB) matching engine written in modern C++20. The
engine maintains bid/ask price levels, matches incoming orders against resting liquidity
using price–time priority, and is designed for low-latency throughput. The project ships
with a static core library (`lob_core`), a CLI driver, Catch2 unit tests, and Google
Benchmark microbenchmarks including a market-data replay harness.

## Building

See the commands below for configuring, building, and testing with CMake presets.

```sh
cmake --preset debug
cmake --build --preset debug
ctest --preset debug
```

## Market-data feeds

The engine is driven at volume from a compact CSV feed (one event per line). The
format is documented in [`data/FORMAT.md`](data/FORMAT.md). The feed layer is:

- a fast hand-rolled **parser** (`lob/feed.hpp`) that loads a whole file into a
  `std::vector<FeedEvent>` up front, so replay does zero file I/O in the timed
  loop;
- a deterministic synthetic **generator** (`lob/generator.hpp`, tool `lob_gen`)
  that produces realistic-ish order flow around a moving mid;
- a **replay driver** (`lob/replay.hpp`) that applies a preloaded event vector to
  a `MatchingEngine` — the function the `lob_bench` replay benchmark times.

```sh
# generate the committed sample (deterministic for a given --seed)
lob_gen --events 100000 --seed 1 data/sample_100k.csv

# replay a feed and print summary stats
lob_cli replay data/sample_100k.csv
```

`data/sample_100k.csv` is the only feed committed to git; larger benchmark feeds
are git-ignored — regenerate them locally (see `data/FORMAT.md`). `lob_cli gen`
mirrors `lob_gen`; run either with `--help` for the full list of knobs.

## Benchmarks

The suite measures the engine from three complementary angles, all built with the
Release preset (`-O3 -march=native -DNDEBUG`):

- **Throughput** (`lob_throughput`) — replays a large in-memory feed end-to-end
  through a `NullSink` engine and times it with `std::chrono::steady_clock` after
  an untimed warm-up run; reports ns/event and events/sec.
- **Latency distribution** (`lob_latency`) — times each order submission
  individually and reports p50/p90/p99/p99.9/max/mean, split into **passive**
  (rested) and **aggressive** (matched) buckets, whose cost profiles differ.
- **Micro-benchmarks** (`lob_bench`, Google Benchmark) — the hot operations in
  isolation: submit-resting, submit-fully-crossing-a-deep-level, and cancel; plus
  the end-to-end replay benchmark.

`bench/run_bench.sh` builds Release, runs all three, and prints a single summary
block — annotated with the CPU, compiler, and flags so the numbers are
reproducible — ready to paste here:

```
================================================================
 Limit Order Book — benchmark summary  (2026-06-15 00:21 UTC)
================================================================
 Machine : Apple M4 (arm64, 10 cores, 16 GB)
 OS      : Darwin 25.4.0
 Compiler: Apple clang version 21.0.0 (clang-2100.0.123.102)
 Flags   : -O3 -march=native -DNDEBUG
 Commit  : e7acc66
================================================================
THROUGHPUT — end-to-end feed replay (1,000,000 events)
  best   : 72.7 ns/event   13.8 M events/sec

LATENCY — per-submit distribution (ns)
  bucket        count    mean   p50   p90   p99  p99.9     max
  passive      196907      72    83    84   125    208   89042
  aggressive   162876     101    83   167   333    958   13125

MICRO (Google Benchmark, isolated hot ops)
  BM_SubmitResting        32.2 ns      31.1 M/s
  BM_SubmitCrossingDeep    485 ns (16 fills/op)
  BM_CancelResting        26.8 ns      37.3 M/s
================================================================
```

Numbers above are illustrative — run `bench/run_bench.sh` to regenerate them for
your machine. Per-op latencies near the steady-clock granularity (~42 ns on Apple
silicon) are quantized; the micro-benchmarks amortize many iterations and so read
finer.

## Internals & the optimization pass

The book is built for the hot path:

- **Price ladder** — each side is a price-indexed flat array (`price → slot` in
  O(1)), with `best_bid`/`best_ask` tracked as explicit indices and advanced
  incrementally. It replaces an `std::map`, trading unbounded price range for
  O(1), cache-local access over a pre-sized band (out-of-band prices spill to a
  small `std::map` fallback, so correctness holds for any input).
- **Pooled intrusive FIFO** — orders rest in an intrusive doubly-linked list of
  pool-allocated nodes (free-list arena), so insert/erase is O(1) and allocates
  nothing once warm.
- **Flat open-addressing id index** — `OrderId → node` in a single contiguous
  table (linear probing, backward-shift deletion), replacing a node-allocating
  `std::unordered_map`.

The steady-state book hot path (submit-rest / cancel / reduce) is
**allocation-free**, verified by `bench/alloc_check.cpp` (a global `new` counter,
run as the `alloc_check` CTest test). See [`DECISIONS.md`](DECISIONS.md) for the
profiler-driven, step-by-step methodology and per-step deltas.

### Before / after (Apple M4, `-O3 -march=native -DNDEBUG`, seed 1)

Baseline = `std::map` + `std::list` + `std::unordered_map`; optimized = ladder +
pooled intrusive FIFO + flat open-addressing index. Same machine, same 1,000,000-
event feed (649,622 trades).

**Throughput — end-to-end replay**

| metric | baseline | optimized | speedup |
|---|---|---|---|
| best   | 73.88 ns/event · 13.535 M/s | 50.09 ns/event · 19.963 M/s | **1.47×** |
| median | 74.73 ns/event · 13.382 M/s | 50.45 ns/event · 19.821 M/s | **1.48×** |

**Latency — per-submit distribution (ns), 500,000 events**

| bucket | version | p50 | p99 | p99.9 | max |
|---|---|---|---|---|---|
| passive    | baseline  | 83 | 125 | 208 | 80334 |
| passive    | optimized | 41 | 83  | 125 | 262958\* |
| aggressive | baseline  | 83 | 333 | 792 | 6209 |
| aggressive | optimized | 83 | 250 | 334 | 3625 |

\* The optimized passive `max` is a one-time cost: the ladder band (~3 MB) is
allocated lazily on the first resting order and charged to that single submit. It
is amortized over the whole run — every percentile through p99.9 improves.

**Micro-benchmarks — isolated hot ops**

| benchmark | baseline | optimized | speedup |
|---|---|---|---|
| BM_SubmitResting      | 33.5 ns | 27.4 ns | 1.22× |
| BM_SubmitCrossingDeep | 535 ns  | 406 ns  | 1.32× |
| BM_CancelResting      | 27.6 ns | 13.5 ns | 2.04× |
