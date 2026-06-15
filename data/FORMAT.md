# Market-data feed format

The matching engine is driven for benchmarks and demos by a **feed**: a plain
CSV file with **one event per line**. The format is deliberately tiny and
fixed-width in columns so it parses fast — the parser splits on commas and reads
integers digit-by-digit, never touching `std::stringstream` (see
[`src/feed.cpp`](../src/feed.cpp)). A whole file is loaded into a
`std::vector<FeedEvent>` up front, so replay does **zero file I/O** in the timed
loop.

## Line format

```
seq,action,order_id,side,type,price,qty,tif
```

Every row carries all eight fields, regardless of action, so a parser never has
to branch on the action to know the column count.

| Field      | Type     | Values                       | Meaning                                              |
| ---------- | -------- | ---------------------------- | ---------------------------------------------------- |
| `seq`      | uint     | `0 …`                        | Monotonic arrival index (informational; replay applies rows in file order). |
| `action`   | char     | `N` `C` `M`                  | **N**ew order / **C**ancel / **M**odify.             |
| `order_id` | uint     | `0 …`                        | Client order id.                                     |
| `side`     | char     | `B` `S`                      | **B**uy / **S**ell.                                  |
| `type`     | char     | `L` `M`                      | **L**imit / **M**arket.                              |
| `price`    | int      | ticks (may be `0`)           | Limit price in integer ticks. `0`/unused for market & cancel rows. |
| `qty`      | uint     | `0 …`                        | Order size. `0`/unused for cancel rows.              |
| `tif`      | char     | `G` `I` `F`                  | **G**TC / **I**OC / **F**OK.                         |

### Which columns matter per action

* **`N` (New)** — all fields are used. A market order (`type = M`) ignores
  `price` (written as `0`) and `tif` (written as `G` as a placeholder; a market
  order carries no time-in-force).
* **`C` (Cancel)** — only `order_id` is used. `side`/`type`/`price`/`qty`/`tif`
  are placeholders (`B,L,0,0,G`).
* **`M` (Modify)** — `order_id`, `price` and `qty` carry the **new** target
  values. `side`/`type`/`tif` are placeholders: the engine's modify keeps the
  resting order's own side, so the feed does not need to restate it.

### Comments, headers, blank lines

* A line whose first character is `#` is a comment and is skipped. The generator
  writes one header comment as the first line:
  `#seq,action,order_id,side,type,price,qty,tif`.
* Blank lines are skipped.
* Trailing `\r` (CRLF files) is tolerated.

### Example

```
#seq,action,order_id,side,type,price,qty,tif
1,N,1,B,L,9998,10,G       # rest a buy at 9998
2,N,2,S,L,10002,8,G       # rest a sell at 10002
3,N,3,B,L,10002,5,G       # marketable buy: crosses the resting ask -> a trade
4,C,1,B,L,0,0,G           # cancel order 1
5,N,4,S,M,0,3,G           # market sell: takes best bid(s)
6,M,2,S,L,10001,8,G       # reprice order 2 down to 10001
```

## Generating feeds

Use the `lob_gen` tool (or `lob_cli gen`). Feeds are **deterministic**: a given
`--seed` always produces the same file, so benchmarks are reproducible.

```sh
# the small sample committed to the repo (100k events, seed 1)
lob_gen --events 100000 --seed 1 data/sample_100k.csv

# big feeds for benchmarking — DO NOT commit these (see .gitignore)
lob_gen --events 1000000  --seed 1 data/feed_1m.csv
lob_gen --events 10000000 --seed 1 data/feed_10m.csv
```

`data/sample_100k.csv` is the only feed checked into git. Larger feeds are
git-ignored — regenerate them locally with the commands above. Run
`lob_gen --help` for the full list of knobs (mid price, spread, depth, order-mix
fractions, size range).

## Replaying a feed

```sh
lob_cli replay data/sample_100k.csv
```

This loads the feed into memory, applies every event to a fresh engine, and
prints a summary: events processed, trades generated, total traded volume, and
the final best bid/ask.
