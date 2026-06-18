# Limit Order Book Matching Engine

A from-scratch, price–time-priority limit order book matching engine in modern C++20.

It maintains bid/ask price levels, crosses incoming orders against resting liquidity in
strict price-then-time order, prints trades at the maker's price, and rests whatever is
left — at ~20M events/sec single-threaded with a zero-allocation steady-state hot path. The
repo ships a static core library (`lob_core`), a CLI driver, a deterministic market-data
generator and CSV replay harness, three benchmark binaries, a 77-case Catch2 test suite
(unit + edge + property/fuzz + invariant checks), and an optional pybind11 Python module.

## Features

- **Order types** — limit and market orders.
- **Time-in-force** — GTC (rest the remainder), IOC (cancel the remainder), FOK
  (all-or-nothing: a check-then-execute that rejects with zero book mutation if it can't
  fill in full).
- **Cancel / modify with correct priority rules** — O(1) cancel by id; modify that keeps
  queue position on a same-price size *decrease* and forfeits time priority (cancel +
  re-enter as a fresh aggressor) on any price change or size *increase*.
- **Trade / fill event stream** — an `EventSink` observer emits accepts, trades, cancels,
  modifies, and rejects in a defined order; a `RecordingSink` captures the interleaved
  stream for inspection. Zero per-event cost when no sink is attached.
- **Market-data replay** — a compact CSV feed format, a fast hand-rolled parser that loads
  a file into memory up front (zero I/O in the timed loop), and a deterministic synthetic
  generator for reproducible benchmark feeds.
- **Python binding** — a pybind11 `lob` module exposing the engine for REPL/notebook use,
  with a cross-language parity test against the C++ suite. Off by default; not on the hot
  path.

## Architecture

```
                          ┌──────────────────────────── MatchingEngine ──────────────────────────────┐
                          │                                                                           │
  feed.csv ──▶ FeedParser │   submit_limit / submit_market / cancel / modify                          │
  (CSV, 1     (parse to   │            │                                                              │
   event/     vector<     │            ▼                                                              │
   line)      FeedEvent>) │     match() core ──── price-time walk over ──────┐                        │
                  │       │            │                                     │                        │
                  ▼       │            ▼                  ┌────────────── OrderBook ───────────────┐  │
              replay() ───┼──▶ apply each event           │  price ladder   flat array  best_idx  │  │
              driver      │            │                  │  per side:      price→slot   tracked   │  │
                          │            │                  │                 O(1)         O(1)       │  │
                          │            ▼                  │      │                                 │  │
                          │     emit events ──▶ EventSink │      ▼                                 │  │
                          │                  (on_trade,   │  intrusive FIFO   ◀── OrderId index ──▶ │  │
                          │                   on_accept,  │  (doubly-linked,      (FlatIdMap,       │  │
                          │                   on_cancel,  │   pool-allocated)      open addressing) │  │
                          │                   …)          └─────────────────────────────────────────┘  │
                          └───────────────────────────────────────────────────────────────────────────┘
                                         │
   pybind11  ◀───── PyEngine wrapper ────┘   (lob module: same engine, Python-owned trade-callback sink)
   `lob`             (owns sink lifetime)
```

**Data structures, and why.** Each side of the book is a **price ladder** — a contiguous
`std::vector<Level>` where a price maps to a slot in O(1) by `index = price - base`, with
`best_bid`/`best_ask` held as explicit array indices and advanced incrementally. It replaces
an `std::map` (O(log n) descent, a heap-allocated tree node per level, scattered cache
misses) with O(1), cache-local access; real flow clusters tightly around the mid, so the
working set stays a few adjacent slots on a handful of cache lines. The FIFO at each level
is an **intrusive doubly-linked list** whose `next`/`prev` links live inside the resting
node, so insert/erase only splice pointers and never allocate; nodes come from an
**object-pool free-list arena** with stable addresses, so a drained node is recycled by the
next rest. A **flat open-addressing `OrderId → node` index** (`FlatIdMap`: linear probing,
splitmix64 finalizer, backward-shift deletion) replaces a node-allocating
`std::unordered_map` and gives O(1) cancel/modify without scanning a level. Net effect: the
steady-state book hot path (rest / fill / cancel / reduce) is **allocation-free**, verified
in CI.

## Matching semantics

**Price–time priority.** Orders are ranked first by price, then by arrival. A more aggressive
price always trades first — higher bids and lower asks rank ahead. Among orders resting at
the *same* price, the earlier arrival trades first, decided by a monotonic engine-assigned
`Sequence` (not a client id, so time priority can't be gamed). Each match step hits the
**front order of the best opposite price level**.

**Maker-price execution / price improvement.** Every trade prints at the **resting (maker)
order's price**, not the aggressor's limit. A crossing aggressor therefore never pays worse
than its limit and is *improved* whenever the resting price is better than its limit — the
order that was on the book first sets the price.

**Modify priority rules** (mirroring real venues):

- A pure quantity **decrease at the same price keeps queue position** — the resting size is
  lowered in place, retaining time priority (shrinking your order disadvantages no one
  behind you).
- **Any price change, or any quantity increase, forfeits time priority** — implemented as
  cancel + re-submit as a fresh aggressor at the back of the (possibly new) level: same
  `OrderId`, new arrival `Sequence`, and it may cross and trade immediately if the new price
  is marketable (improving price or growing size must not let you jump the queue on an old
  timestamp).
- A modify is reported as a single `on_order_modified` regardless of which path it took; an
  unknown / non-resting id is rejected with no book change.

**Validation / self-trade policy.** Quantity must be > 0; a limit price must be > 0; an
`OrderId` already live on the book is rejected ("duplicate live order id"). An invalid
submission is rejected with zero book mutation (no trades, no resting node, no sequence
consumed). Owner-based self-trade prevention is intentionally out of scope (the `Order` type
carries no owner).

## Benchmarks

Baseline = `std::map` price levels + `std::list` FIFO + `std::unordered_map` index.
Optimized = price ladder + pooled intrusive FIFO + flat open-addressing index. **Same
machine, same 1,000,000-event feed (seed 1, 649,622 trades).**

| | |
|---|---|
| Machine  | Apple M4 (arm64, 10 cores, 16 GB) |
| OS       | Darwin 25.4.0 |
| Compiler | Apple clang 21.0.0 (clang-2100.0.123.102) |
| Flags    | `-O3 -march=native -DNDEBUG` |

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

\* A one-time cost: the ~3 MB ladder band is allocated lazily on the first resting order and
charged to that single submit. It amortizes over the run — every percentile through p99.9
improves.

**Micro-benchmarks — isolated hot ops (Google Benchmark)**

| benchmark | baseline | optimized | speedup |
|---|---|---|---|
| BM_SubmitResting      | 33.5 ns | 27.4 ns | 1.22× |
| BM_SubmitCrossingDeep | 535 ns  | 406 ns  | 1.32× |
| BM_CancelResting      | 27.6 ns | 13.5 ns | 2.04× |

> All figures are **single-threaded** on the stated hardware; regenerate for your machine
> with `bench/run_bench.sh`. Per-op latencies are quantized to the `steady_clock` granularity
> (~42 ns on Apple silicon) — read the micro-benchmarks (which amortize iterations) for finer
> resolution. See [`DECISIONS.md`](DECISIONS.md) for the profiler-driven, per-step deltas.

## Build & run

CMake ≥ 3.20, a C++20 compiler. Catch2, Google Benchmark, and pybind11 are pulled in by
`FetchContent`.

```sh
# configure / build / test (Debug runs the invariant audit; Release for perf)
cmake --preset debug   && cmake --build --preset debug   && ctest --preset debug
cmake --preset release && cmake --build --preset release && ctest --preset release
```

```sh
# generate a feed (deterministic for a given --seed; --help for all knobs)
./build/release/bin/lob_gen --events 1000000 --seed 1 data/feed_1m.csv

# replay a feed: prints events processed, trades, traded volume, final best bid/ask
./build/release/bin/lob_cli replay data/feed_1m.csv
#   lob_cli gen … mirrors lob_gen. data/sample_100k.csv is the only feed in git;
#   larger feeds are git-ignored — regenerate locally.

# run all three benchmarks and print one annotated summary block
bench/run_bench.sh
```

```sh
# Python module — off by default; pip route builds the same CMake target
python -m venv .venv && source .venv/bin/activate
pip install .            # builds + installs the `lob` extension module
python python/example.py
pytest python/           # cross-language parity test
```

```python
import lob
engine = lob.MatchingEngine()
engine.set_trade_callback(lambda t: print(f"{t.quantity} @ {t.price}"))
engine.submit_limit(1, lob.Side.Sell, 100, 5)         # rest an ask
r = engine.submit_limit(2, lob.Side.Buy, 100, 5)      # crossing buy
print(r.status)                                       # OrderStatus.Filled
```

See [`python/README.md`](python/README.md) for the plain-CMake + `PYTHONPATH` route and
[`data/FORMAT.md`](data/FORMAT.md) for the feed spec.

## Design decisions & trade-offs

- **Integer-tick prices.** `Price` is a signed integer count of ticks, never a float.
  Floating-point can't represent most decimal prices exactly, which makes the equality
  comparisons matching relies on unreliable and accumulates rounding error. Integers make
  every comparison and arithmetic operation exact; the tick→currency mapping lives outside
  the type.
- **Price-ladder band assumption.** The ladder spans a bounded `kCapacity = 1<<17` ticks
  (~3 MB/side), sized once lazily and recentred on the first resting price. Prices outside
  the band spill to a small `std::map` fallback so the book stays correct for *any* input —
  a safety net a realistic feed never touches. The bet: O(1) cache-local indexing is worth a
  pre-sized band, because real instruments trade in a tight, known range.
- **Intrusive lists + object pool.** Intrusive FIFO links live in the node, so insert/erase
  splice pointers without allocating; a free-list arena (storage in a `std::deque` for stable
  addresses) recycles drained nodes. Kills the per-order `std::list` malloc/free that the
  profiler showed dominating.
- **Zero-allocation hot path.** The book hot path (rest / cancel / reduce / fill) performs
  no heap allocation in steady state — verified by `bench/alloc_check.cpp`, a global `new`
  counter run as the `alloc_check` CTest test, so any regression that reintroduces hidden
  heap traffic fails the suite. (The one remaining hot-path allocation, the
  `std::vector<Trade>` in the public `OrderResult`, is part of the stable API, absent on the
  rest/cancel path, and reported rather than hidden.)
- **`std::map` first, then the ladder.** The book was built and fully tested on STL
  containers first (correct, simple, obviously right), then optimized **profiler-first**:
  macOS `sample` showed allocation dominating, so the work was ordered pool → ladder → flat
  index, each step measured in isolation. Correctness was locked down before performance was
  chased.

## Testing

- **Unit** — per-component Catch2 suites for types, the order book container, the engine's
  matching rules, the event stream ordering contract, and the feed parser round-trip.
- **Edge cases** — FOK at exact/insufficient depth, IOC remainders, market orders into an
  empty side, duplicate-live-id rejection, cancel/modify of unknown ids, modify priority
  paths.
- **Property / fuzz** — thousands of random *valid* operations hammered through the engine,
  asserting the book's structural invariants after **every** operation.
- **Invariant checks** — `OrderBook::check_invariants()` (Debug/test-only) audits the
  ladder, the fallback map, level aggregates, the best-price index, and the id↔node
  bijection; the fuzz suite drives it hard.
- **Allocation check** — `alloc_check` asserts zero heap traffic on the steady-state hot
  path.
- **Cross-language parity** — `python/test_parity.py` replays scenarios from the C++ tests
  through the pybind11 module and asserts identical fills, demonstrating the binding
  reproduces C++ matching across the language boundary.

77 test cases total; Debug and Release both green. CI runs the suite (`.github/workflows/ci.yml`).

## Limitations / future work

- **Single-threaded.** One engine, one thread; all benchmarks are single-threaded.
- **Lock-free SPSC ingest.** A single-producer/single-consumer ring buffer to decouple feed
  ingestion from matching is a natural next step.
- **Binary ITCH-style feed.** The CSV feed is human-readable but parse-bound; a fixed-width
  binary (ITCH/OUCH-style) format would cut decode cost and better model a real exchange.
- **Multiple instruments.** One `OrderBook` per symbol, sharded — the engine is written
  around a single book today.
- **Persistence.** No journaling / snapshot / replay-to-recover; the book is in-memory only.
