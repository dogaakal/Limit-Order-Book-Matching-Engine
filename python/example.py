"""Drive the C++ matching engine from Python.

Builds a small book, sends a few crossing orders, and prints the resulting
fills — both via the returned OrderResult and via a Python trade callback.

Run after building/installing the `lob` module (see python/README.md):

    python python/example.py
"""

import lob


def main() -> None:
    engine = lob.MatchingEngine()

    # Attach a Python callable as a trade observer. The engine invokes it once
    # per printed execution, in order. (This shim lives only in the binding; the
    # C++ benchmark path never constructs it.)
    engine.set_trade_callback(
        lambda t: print(
            f"  [callback] {t.quantity} @ {t.price} "
            f"(aggressor {t.aggressor_id} hit resting {t.resting_id})"
        )
    )

    # Rest some asks at increasing prices: 100, 101, 102.
    print("Resting asks 5@100, 5@101, 5@102 ...")
    engine.submit_limit(1, lob.Side.Sell, 100, 5)
    engine.submit_limit(2, lob.Side.Sell, 101, 5)
    engine.submit_limit(3, lob.Side.Sell, 102, 5)
    print(f"best_bid={engine.best_bid()}  best_ask={engine.best_ask()}\n")

    # A crossing buy that sweeps the two cheapest levels and part of the third.
    print("Submitting buy 11@102 (should sweep 100, 101, and 1 unit at 102) ...")
    result = engine.submit_limit(10, lob.Side.Buy, 102, 11)
    print(f"  result: {result}  status={result.status}")
    for fill in result.fills:
        print(f"  fill: {fill.quantity} @ {fill.price} from resting {fill.resting_id}")
    print(f"best_bid={engine.best_bid()}  best_ask={engine.best_ask()}\n")

    # 4 units remain resting at 102. A market buy for 6 takes all 4 and is then
    # partially filled (a market order never rests; the remainder is cancelled).
    print("Submitting market buy for 6 units against remaining asks ...")
    market = engine.submit_market(20, lob.Side.Buy, 6)
    print(f"  result: {market}  status={market.status}")
    print(f"best_bid={engine.best_bid()}  best_ask={engine.best_ask()}")


if __name__ == "__main__":
    main()
