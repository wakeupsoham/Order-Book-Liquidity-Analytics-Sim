from __future__ import annotations

import json
from typing import Any

import pytest
from obl_ingestion.binance import (
    Normalizer,
    RequestBudget,
    RestError,
    ServerShutdown,
    depth_weight,
    stream_path,
)
from obl_ingestion.instrument import Instrument
from obl_ingestion.records import Kind, Record

NORMALIZER = Normalizer(Instrument("binance", "BTCUSDT", 2, 5))

DEPTH = {
    "e": "depthUpdate", "E": 1797934061814640, "s": "BTCUSDT", "U": 105, "u": 108,
    "b": [["45366.34000000", "1.57806000"], ["45343.15000000", "0.00000000"]],
    "a": [["45366.35000000", "2.88554000"]],
}  # fmt: skip
TRADE = {
    "e": "aggTrade", "E": 1797934061787839, "s": "BTCUSDT", "a": 41, "p": "45366.34000000",
    "q": "0.00012000", "f": 70, "l": 72, "T": 1797934061787550, "m": True, "M": True,
}  # fmt: skip
QUOTE = {
    "u": 107, "s": "BTCUSDT", "b": "45366.34000000", "B": "1.57806000",
    "a": "45366.35000000", "A": "2.88554000",
}  # fmt: skip


def parse(stream: str, data: Any) -> Record:
    out = NORMALIZER.message(json.dumps({"stream": stream, "data": data}), 11, 22, 3)
    assert isinstance(out, Record)
    return out


def test_depth() -> None:
    r = parse("btcusdt@depth@100ms", DEPTH)
    assert r.kind is Kind.DEPTH
    assert (r.first_id, r.last_id, r.exchange_ts_us) == (105, 108, 1797934061814640)
    assert (r.recv_wall_us, r.recv_mono_ns, r.conn_id) == (11, 22, 3)
    assert r.bids is not None and r.asks is not None
    assert r.bids.prices == [4536634, 4534315]
    assert r.bids.qtys == [157806, 0]
    assert r.asks.prices == [4536635]


def test_trade_keeps_the_exchange_maker_flag() -> None:
    r = parse("btcusdt@aggTrade", TRADE)
    assert r.kind is Kind.TRADE
    assert (r.trade_id, r.price, r.qty) == (41, 4536634, 12)
    assert (r.first_id, r.last_id, r.trade_ts_us) == (70, 72, 1797934061787550)
    assert r.buyer_is_maker is True


def test_quote_has_no_exchange_time() -> None:
    r = parse("btcusdt@bookTicker", QUOTE)
    assert r.kind is Kind.BOOK_TICKER
    assert r.last_id == 107
    assert r.exchange_ts_us is None
    assert r.asks is not None and r.asks.qtys == [288554]


def test_a_missing_quote_side_is_empty() -> None:
    r = parse("btcusdt@bookTicker", QUOTE | {"b": "0.00000000", "B": "0.00000000"})
    assert r.bids is not None and len(r.bids) == 0


@pytest.mark.parametrize(
    "change",
    [
        {"U": "105"},
        {"U": None},
        {"u": -1},
        {"u": 1.5},
        {"s": "ETHUSDT"},
        {"b": "x"},
        {"b": [["1.0"]]},
        {"b": [["1.0", "1.0", "1.0"]]},
        {"b": [[1.0, 1.0]]},
        {"b": [["45366.341", "1.0"]]},
        {"b": [["45366.34", "-1.0"]]},
        {"a": [["NaN", "1.0"]]},
        {"a": [["1.0", "99999999999999999999"]]},
        {"a": [["1.0", "1.0"]] * 20_001},
    ],
    ids=lambda c: str(c)[:40],
)
def test_bad_depth_forces_a_resync(change: dict[str, Any]) -> None:
    r = parse("btcusdt@depth@100ms", DEPTH | change)
    assert r.kind is Kind.DEPTH_REJECTED
    assert r.detail


@pytest.mark.parametrize("name", ["E", "s", "U", "u", "b", "a"])
def test_missing_depth_fields_are_rejected(name: str) -> None:
    data = {k: v for k, v in DEPTH.items() if k != name}
    assert parse("btcusdt@depth@100ms", data).kind is Kind.DEPTH_REJECTED


@pytest.mark.parametrize(
    "text",
    ["", "{", "null", "[]", "5", '{"stream": 5, "data": {}}', '{"stream": "x"}', "[" * 100_000,
     '{"stream": "btcusdt@kline_1m", "data": {}}', b"\xff\xfe\x00"],
    ids=lambda t: repr(t)[:30],
)  # fmt: skip
def test_unidentifiable_messages_count_as_lost_depth(text: str | bytes) -> None:
    r = NORMALIZER.message(text, 1, 1, 1)
    assert isinstance(r, Record)
    assert r.kind is Kind.DEPTH_REJECTED
    assert len(r.detail or "") < 2_000


@pytest.mark.parametrize("change", [{"m": 1}, {"q": "0.00000000"}, {"p": "-1"}, {"a": None}])
def test_a_bad_trade_does_not_condemn_the_book(change: dict[str, Any]) -> None:
    assert parse("btcusdt@aggTrade", TRADE | change).kind is Kind.REJECTED


def test_server_shutdown() -> None:
    text = json.dumps({"stream": "!serverShutdown", "data": {"e": "serverShutdown", "T": 1}})
    assert isinstance(NORMALIZER.message(text, 1, 1, 1), ServerShutdown)


def test_bad_snapshots_raise() -> None:
    for body in (b"", b"{}", b'{"lastUpdateId":1,"bids":[["1.001","1"]],"asks":[]}'):
        with pytest.raises(ValueError):
            NORMALIZER.snapshot(body, 5000, 1, 1, 1)


def test_stream_path() -> None:
    assert stream_path("BTCUSDT").startswith("/stream?streams=btcusdt@depth@100ms/btcusdt@aggTrade")


def test_budget_is_a_sliding_window() -> None:
    now = 0.0
    budget = RequestBudget(500, clock=lambda: now)
    budget.spend(250)
    now = 30.0
    budget.spend(250)
    with pytest.raises(RestError, match="budget"):
        budget.spend(1)
    now = 60.0
    budget.spend(250)  # only the first request has expired
    with pytest.raises(RestError):
        budget.spend(1)


def test_budget_honours_retry_after() -> None:
    now = 0.0
    budget = RequestBudget(500, clock=lambda: now)
    budget.block(120)
    budget.block(5)  # a shorter wait never shortens a longer one
    now = 119.0
    with pytest.raises(RestError, match="rate limited"):
        budget.spend(1)
    now = 120.0
    budget.spend(1)


def test_depth_weights_match_the_exchange_table() -> None:
    assert [depth_weight(n) for n in (100, 101, 1000, 5000, 7500)] == [5, 25, 50, 250, 500]
