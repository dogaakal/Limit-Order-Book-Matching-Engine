# `lob` — Python bindings for the C++ matching engine

This package exposes the C++ limit-order-book matching engine to Python as the
`lob` extension module, built with [pybind11](https://pybind11.readthedocs.io/)
(pulled in by CMake's `FetchContent`).

> **Why this exists.** The binding is for **ergonomics and experimentation** —
> driving the book from a REPL, a notebook, or a quick parity test, and bridging
> the C++ and Python halves of the portfolio in one repo. It is **not** the
> latency-critical path: the hot path is pure C++ and is measured by the C++
> benchmarks under [`bench/`](../bench). The Python trade-callback shim is only
> ever constructed from Python and never touches the benchmark path.

## What's exposed

- `MatchingEngine` with `submit_limit`, `submit_market`, `cancel`, `modify`,
  `best_bid`, `best_ask` (plus `volume_at`, `depth`, `contains`).
- `Trade` and `OrderResult` as read-only Python objects (`OrderResult.fills` is a
  `list[Trade]`).
- The enums `Side`, `OrderType`, `TimeInForce`, and `OrderStatus`.
- `set_trade_callback(fn)` / `clear_trade_callback()` to attach a Python callable
  that receives each printed `Trade`.

## Build & install

Both routes compile the same CMake target (`bindings/CMakeLists.txt`), which is
gated behind `-DLOB_BUILD_PYTHON=ON` so a normal C++ build is unaffected.

### Option A — `pip install` (scikit-build-core)

Builds a wheel and installs `lob` into your environment. Run from the **repo
root** (where `pyproject.toml` lives):

```bash
python -m venv .venv && source .venv/bin/activate
pip install .            # build + install the `lob` module
pip install .[test]      # ...also pull in pytest
```

Then, from anywhere:

```bash
python python/example.py
pytest python/
```

An editable/iterative dev install also works:

```bash
pip install scikit-build-core pybind11   # not strictly needed; CMake fetches pybind11
pip install --no-build-isolation -e .
```

### Option B — plain CMake build + `PYTHONPATH`

Build just the module in-tree and point Python at the output directory:

```bash
cmake -S . -B build/python -DLOB_BUILD_PYTHON=ON \
      -DLOB_BUILD_TESTS=OFF -DLOB_BUILD_BENCH=OFF -DLOB_BUILD_APPS=OFF \
      -DCMAKE_BUILD_TYPE=Release
cmake --build build/python --target lob

# The compiled module lands in build/python/lib (CMAKE_LIBRARY_OUTPUT_DIRECTORY),
# e.g. lob.cpython-312-darwin.so. Put that directory on PYTHONPATH:
export PYTHONPATH="$PWD/build/python/lib:$PYTHONPATH"

python python/example.py
pytest python/
```

## Quick start

```python
import lob

engine = lob.MatchingEngine()
engine.set_trade_callback(lambda t: print(f"{t.quantity} @ {t.price}"))

engine.submit_limit(1, lob.Side.Sell, 100, 5)        # rest an ask
result = engine.submit_limit(2, lob.Side.Buy, 100, 5)  # crossing buy
print(result.status)                                  # OrderStatus.Filled
print(engine.best_bid(), engine.best_ask())           # None None
```

## Parity with the C++ suite

[`test_parity.py`](test_parity.py) mirrors scenarios from the C++ tests
(`tests/test_engine.cpp`) — same orders, same expected fills — so a passing
`pytest python/` run demonstrates the binding faithfully reproduces the C++
matching behaviour across the language boundary.
