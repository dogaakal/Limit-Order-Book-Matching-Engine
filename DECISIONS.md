# Decisions & Performance Log

## Baseline benchmark numbers ("before")

Recorded 2026-06-15 via `bench/run_bench.sh`. These are the reference figures to
compare future optimization work against. Regenerate with `bench/run_bench.sh`.

### Environment

| | |
|---|---|
| Machine  | Apple M4 (arm64, 10 cores, 16 GB) |
| OS       | Darwin 25.4.0 |
| Compiler | Apple clang version 21.0.0 (clang-2100.0.123.102) |
| Flags    | `-O3 -march=native -DNDEBUG` |
| Commit   | e7acc66 |

### A) Throughput — end-to-end feed replay

1,000,000 events (seed 1), NullSink, 7 timed reps after one untimed warm-up.
649,622 trades replayed.

| metric | ns/event | M events/sec |
|---|---|---|
| best   | 74.02 | 13.510 |
| median | 75.26 | 13.287 |

### B) Latency distribution — per-submit (ns)

500,000 events (seed 1), New submits timed individually; cancels/modifies churn
the book untimed.

| bucket     | count  | mean | p50 | p90 | p99 | p99.9 | max   |
|---|---|---|---|---|---|---|---|
| passive    | 196907 | 75   | 83  | 125 | 167 | 209   | 91709 |
| aggressive | 162876 | 106  | 84  | 208 | 334 | 792   | 13834 |
| all        | 359783 | 89   | 83  | 167 | 292 | 584   | 91709 |

Note: per-op latencies are quantized to the steady_clock granularity (~42 ns on
Apple silicon); treat the percentile steps as bucketed, not exact. The micro-
benchmarks below amortize many iterations and so read finer.

### Micro-benchmarks — isolated hot ops (Google Benchmark)

| benchmark             | time    | throughput        | notes        |
|---|---|---|---|
| BM_SubmitResting      | 34.2 ns | 29.50 M/s         |              |
| BM_SubmitCrossingDeep | 540 ns  | 1.87 M/s          | 16 fills/op  |
| BM_CancelResting      | 27.2 ns | 36.86 M/s         |              |

(Re-measured baseline on the same machine just before the optimization pass:
throughput best **73.88 ns/event / 13.535 M/s**; micro 33.5 / 535 / 27.6 ns. These
are the figures the per-step deltas below are measured against.)

## Profiler findings (drives the order of work)

Profiled the Release `lob_throughput` binary (2M-event feed, 200 reps) with
macOS `sample` (statistical CPU profiler; `perf`/`valgrind` are unavailable on
Apple silicon, `xctrace`/Instruments was the alternative). The hot leaves, by
sample count:

| cost centre | what it is | ~samples |
|---|---|---|
| `_malloc` / `operator new` / `operator delete` | per-node heap traffic | ~370 |
| `std::__hash_table::__erase_unique` + nodes | the `unordered_map` id index | ~110 |
| `std::__tree_remove` / `__tree_balance_after_insert` | the `std::map` price levels | ~40 |
| `_platform_memset` / `_platform_bzero` | zeroing freshly-malloc'd nodes | — |

Verdict: **allocation dominates.** Every `rest()` mallocs a `std::list` node
(and a `std::map` tree node on a new price); every drain/cancel frees them and
erases a hash node. So the work is ordered allocation-first:

1. **Object pool + intrusive list** — kills the per-order `std::list` malloc/free
   (the single biggest contributor, hit on every rest/drain/cancel).
2. **Price ladder** — replaces `std::map` (O(log n) + per-level tree-node malloc)
   with an O(1) cache-local array.
3. **Open-addressing id index** — the `unordered_map` is the next-largest leaf
   (~110 samples), so it is worth replacing *after* 1 & 2, then re-measuring.

## Step 1 — object pool + intrusive doubly-linked FIFO

Replaced `std::list<Order>` at each level with an intrusive doubly-linked list
(`next`/`prev` live in a pool-backed `OrderNode` that wraps `Order`), and added
an `OrderPool` free-list arena (storage in a `std::deque` so node addresses are
stable; drained nodes are recycled). `std::map` price levels and the
`unordered_map` index are unchanged in this step, to isolate the delta. The id
index now stores `OrderNode*` instead of a `{side, price, list-iterator}`
Locator.

> Intrusive-but-clean note: the task asks for `next`/`prev` "inside Order". The
> public `Order` DTO is deliberately kept byte-identical (it is part of the
> stable API and is copied into trades/results); the links live in the
> `OrderNode` that embeds it, so the FIFO is still genuinely intrusive (no
> separate list-cell allocation) without polluting the wire type.

Hot path is now allocation-free in steady state (acquire hits the free list).
Tests: 77/77 green in Debug (invariants exercised) and Release.

| metric | before | after step 1 | delta |
|---|---|---|---|
| throughput best (ns/event) | 73.88 | 64.20 | −13.1% |
| throughput best (M/s)      | 13.535 | 15.576 | +15.1% |
| BM_SubmitResting           | 33.5 ns | 27.4 ns | −18% |
| BM_SubmitCrossingDeep      | 535 ns | 408 ns | −24% |
| BM_CancelResting           | 27.6 ns | 18.2 ns | −34% |

## Step 2 — price ladder (flat array) replacing std::map

Each side is now a price-indexed `std::vector<BookLevel>` (`SideLadder`): a price
maps to a slot in O(1) by `index = price - base`, with best_bid/best_ask tracked
as an explicit array index and advanced incrementally (a new aggressive level
moves it; draining the best level scans to the next occupied slot in the
worse-price direction — a short hop, since real flow clusters near the mid).
That removes the `std::map`'s O(log n) descent, its per-level tree-node malloc,
and the scattered-node cache misses.

**Band & fallback (the trade-off).** The array spans a bounded band of
`kCapacity = 1<<17` ticks (~3 MB/side), sized once lazily and recentred on the
first resting price. Prices *outside* the band spill to a small `std::map`
fallback so the book stays correct for any input. The justification: O(1) +
cache-local indexing in exchange for a pre-sized band, which is the right call
because real instruments (and the synthetic feed's random-walking ~10k mid)
trade in a tight, known range — the fallback is a correctness safety net that a
realistic feed never touches, not a hot path. The unbounded-price generality of
`std::map` isn't worth its per-access log-n pointer chase when the working set
is a few dozen adjacent slots.

Tests: 77/77 green in Debug (invariants now audit the ladder + fallback) and
Release.

| metric | step 1 | after step 2 | delta vs step 1 |
|---|---|---|---|
| throughput best (ns/event) | 64.20 | 58.11 | −9.5% |
| throughput best (M/s)      | 15.576 | 17.209 | +10.5% |
| BM_SubmitResting           | 27.4 ns | 26.2 ns | −4% |
| BM_SubmitCrossingDeep      | 408 ns | 453 ns | +11% (noisy; fill-front now reconciles array vs fallback best) |
| BM_CancelResting           | 18.2 ns | 16.2 ns | −11% |

### Re-profile after step 2 (drives step 3)

`_malloc` samples fell from ~267 to ~124. The two remaining allocation sources,
by call-tree:

1. **`MatchingEngine::match` → `std::vector<Trade> fills`** — the largest, an
   alloc+free per *trading* submission. This buffer is part of the public
   `OrderResult` return type, so it can't be removed without an API change; it
   is unchanged from the baseline and absent on the resting/cancel paths. Noted,
   not removed (see step 4).
2. **`std::unordered_map` (`__hash_table`)** — libc++'s node-based map allocates
   a node per `rest()` insert and frees it per drain/cancel, *and* shows ~40
   samples of probe/erase cost. It is the largest **removable** remaining cost,
   so step 3 (open addressing) is warranted by the profile.

## Step 3 — open-addressing flat id index (profile-justified)

The profile (not a guess) showed the `std::unordered_map` id index both costing
probe/erase time and allocating a node per insert. Replaced it with `FlatIdMap`
(`include/lob/flat_id_map.hpp`): a single contiguous array, linear probing, a
splitmix64 finalizer to scatter the dense increasing ids, and **backward-shift
deletion** (no tombstones) so the feed's relentless insert/erase churn never
degrades the table. Lookups touch one cache line in the common case and inserts
never hit the allocator (the table only reallocates on a rare 2× growth).

Tests: 77/77 green in Debug (the index↔node bijection invariant exercises it
hard under the fuzz suite) and Release.

| metric | step 2 | after step 3 | delta vs step 2 |
|---|---|---|---|
| throughput best (ns/event) | 58.11 | 49.61 | −14.6% |
| throughput best (M/s)      | 17.209 | 20.156 | +17.1% |
| BM_SubmitResting           | 26.2 ns | 27.1 ns | ~flat |
| BM_SubmitCrossingDeep      | 453 ns | 412 ns | −9% |
| BM_CancelResting           | 16.2 ns | 13.1 ns | −19% |

## Step 4 — verify zero heap allocation on the hot path

`bench/alloc_check.cpp` installs a global `operator new`/`delete` that counts
allocations while *armed*. It warms the engine (growing the pool, the id-index
table and the ladder band with counting off), then arms the counter and runs a
steady-state churn region — cancel the oldest live id, rest a fresh one, 2,000,000
times, holding a 50k working set. Result:

```
book hot path (rest+cancel churn, 2000000 ops): 0 allocations   -> PASS
matching path (50000 crossing submits): 150000 allocations
        (API-mandated OrderResult.fills vectors)
```

So the book hot path (rest / cancel / reduce, pool, ladder, id index) is
**allocation-free in steady state**. The only remaining hot-path allocation is
the `std::vector<Trade>` inside the public `OrderResult` returned by a *matching*
submit (~3 reallocs per crossing call as the vector grows) — that buffer is part
of the stable API, not a book internal, is unchanged from the baseline, and is
absent on the resting/cancel path. It is reported rather than hidden. The check
is registered with CTest (`alloc_check`), so any regression that reintroduces
hidden heap traffic fails the suite.

## Final before/after summary (same machine, same feed)

Apple M4 (arm64), Apple clang 21.0.0, `-O3 -march=native -DNDEBUG`, seed 1.
Baseline = `std::map` price levels + `std::list` FIFO + `std::unordered_map`
index. Optimized = price ladder + pooled intrusive FIFO + flat open-addressing
index.

### Throughput — end-to-end replay (1,000,000 events, 649,622 trades)

| metric | baseline | optimized | speedup |
|---|---|---|---|
| best   | 73.88 ns/event · 13.535 M/s | 50.09 ns/event · 19.963 M/s | **1.47×** |
| median | 74.73 ns/event · 13.382 M/s | 50.45 ns/event · 19.821 M/s | **1.48×** |

### Latency — per-submit distribution (ns), 500,000 events

| bucket | ver | p50 | p99 | p99.9 | max |
|---|---|---|---|---|---|
| passive    | baseline  | 83 | 125 | 208 | 80334 |
| passive    | optimized | 41 | 83  | 125 | 262958* |
| aggressive | baseline  | 83 | 333 | 792 | 6209 |
| aggressive | optimized | 83 | 250 | 334 | 3625 |

\* The optimized passive `max` outlier is the **one-time** lazy allocation of the
ladder band (a ~3 MB vector, zero-initialized + first-touch page faults) charged
to whichever single submit first rests an order. It is a fixed startup cost
amortized over the whole run, not a per-event cost — every percentile through
p99.9 improves; only the lone max sample reflects it.

### Micro-benchmarks — isolated hot ops

| benchmark | baseline | optimized | speedup |
|---|---|---|---|
| BM_SubmitResting      | 33.5 ns | 27.4 ns | 1.22× |
| BM_SubmitCrossingDeep | 535 ns  | 406 ns  | 1.32× |
| BM_CancelResting      | 27.6 ns | 13.5 ns | 2.04× |
