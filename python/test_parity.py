"""Parity test: prove the Python binding matches the C++ behaviour.

These scenarios mirror cases from the C++ suite (tests/test_engine.cpp) — same
orders, same expected fills — so a passing run here demonstrates the pybind11
binding faithfully exposes the same matching engine across the language boundary.

Run after building/installing the `lob` module (see python/README.md):

    pytest python/
"""

import lob


def test_import_and_enums():
    # The module imports and the enums are bound with the expected members.
    assert hasattr(lob, "MatchingEngine")
    assert {lob.Side.Buy, lob.Side.Sell}
    assert {lob.OrderType.Limit, lob.OrderType.Market}
    assert {lob.TimeInForce.GTC, lob.TimeInForce.IOC, lob.TimeInForce.FOK}


def test_resting_buy_fully_filled_by_crossing_sell():
    # Mirrors C++: "resting buy fully filled by a crossing sell at the resting
    # price".
    engine = lob.MatchingEngine()

    rest = engine.submit_limit(1, lob.Side.Buy, 100, 10)
    assert rest.status == lob.OrderStatus.Resting
    assert rest.fills == []
    assert rest.remaining_quantity == 10
    assert engine.best_bid() == 100

    sell = engine.submit_limit(2, lob.Side.Sell, 100, 10)
    assert sell.status == lob.OrderStatus.Filled
    assert sell.remaining_quantity == 0
    assert len(sell.fills) == 1

    t = sell.fills[0]
    assert t.aggressor_id == 2
    assert t.resting_id == 1
    assert t.price == 100
    assert t.quantity == 10

    # Book empty on both sides.
    assert engine.best_bid() is None
    assert engine.best_ask() is None
    assert not engine.contains(1)


def test_price_priority_better_asks_fill_first():
    # Mirrors C++: "price priority: better-priced asks fill before worse ones".
    engine = lob.MatchingEngine()

    # Rest asks out of price order to prove the book sorts them.
    engine.submit_limit(1, lob.Side.Sell, 102, 5)
    engine.submit_limit(2, lob.Side.Sell, 100, 5)  # best (lowest)
    engine.submit_limit(3, lob.Side.Sell, 101, 5)

    # Buy willing to pay up to 102 for 11 units.
    buy = engine.submit_limit(10, lob.Side.Buy, 102, 11)
    assert buy.status == lob.OrderStatus.Filled
    assert len(buy.fills) == 3

    # Cheapest first: 100, then 101, then 1 unit at 102.
    assert (buy.fills[0].resting_id, buy.fills[0].price, buy.fills[0].quantity) == (2, 100, 5)
    assert (buy.fills[1].resting_id, buy.fills[1].price, buy.fills[1].quantity) == (3, 101, 5)
    assert (buy.fills[2].resting_id, buy.fills[2].price, buy.fills[2].quantity) == (1, 102, 1)

    # 4 units of the 102 ask remain.
    assert engine.volume_at(lob.Side.Sell, 102) == 4


def test_time_priority_same_price_fifo():
    # Mirrors C++: "time priority: same price fills in arrival order".
    engine = lob.MatchingEngine()
    engine.submit_limit(1, lob.Side.Sell, 100, 5)
    engine.submit_limit(2, lob.Side.Sell, 100, 5)
    engine.submit_limit(3, lob.Side.Sell, 100, 5)

    buy = engine.submit_limit(10, lob.Side.Buy, 100, 12)
    assert buy.status == lob.OrderStatus.Filled
    assert [(f.resting_id, f.quantity) for f in buy.fills] == [(1, 5), (2, 5), (3, 2)]

    assert engine.volume_at(lob.Side.Sell, 100) == 3
    assert not engine.contains(1)
    assert not engine.contains(2)
    assert engine.contains(3)


def test_trade_callback_receives_fills():
    # The Python EventSink shim: an attached callable receives each trade.
    engine = lob.MatchingEngine()
    seen = []
    engine.set_trade_callback(lambda t: seen.append((t.resting_id, t.quantity, t.price)))

    engine.submit_limit(1, lob.Side.Sell, 100, 5)
    engine.submit_limit(2, lob.Side.Sell, 101, 5)
    engine.submit_limit(10, lob.Side.Buy, 101, 8)

    assert seen == [(1, 5, 100), (2, 3, 101)]


def test_fok_rejects_when_unfillable_without_touching_book():
    # FOK that cannot fill in full is rejected with no trades and no book change.
    engine = lob.MatchingEngine()
    engine.submit_limit(1, lob.Side.Sell, 100, 5)

    res = engine.submit_limit(2, lob.Side.Buy, 100, 10, lob.TimeInForce.FOK)
    assert res.status == lob.OrderStatus.Rejected
    assert res.fills == []
    # The resting ask is untouched.
    assert engine.volume_at(lob.Side.Sell, 100) == 5
