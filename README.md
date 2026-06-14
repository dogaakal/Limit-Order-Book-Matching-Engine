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
