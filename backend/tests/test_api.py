"""The HTTP endpoints of a server capturing from the fake exchange."""

from __future__ import annotations

import asyncio
import json
import struct
import time
from pathlib import Path
from types import SimpleNamespace

import pytest
from conftest import running
from fake_exchange import SYMBOL, FakeExchange
from obl_backend import schemas
from obl_backend.heatmap import encode
from obl_backend.sessions import read_session
from obl_ingestion.settings import Settings
from pydantic import ValidationError

HEADER = struct.Struct("<HHHHIIddddddd")


def columns(data: bytes) -> list[dict]:
    """Decodes heat map columns from the documented layout, not the encoder."""
    out, at = [], 0
    names = "version bid_rows ask_rows pad index length start end bin bid_low ask_low bid ask"
    while at < len(data):
        column = dict(zip(names.split(), HEADER.unpack_from(data, at), strict=True))
        cells = struct.unpack_from(f"<{(column['length'] - 72) // 4}f", data, at + 72)
        b, a = column["bid_rows"], column["ask_rows"]
        assert len(cells) == 2 * (b + a)
        column |= {
            "bid_avg": cells[:b],
            "bid_peak": cells[b : 2 * b],
            "ask_avg": cells[2 * b : 2 * b + a],
            "ask_peak": cells[2 * b + a :],
        }
        out.append(column)
        at += column["length"]
    assert at == len(data)
    return out


def assert_true_book(exchange: FakeExchange, book: dict, depth: int) -> None:
    bids, asks = exchange.history[book["last_update_id"]]
    for name, side, reverse in (("bids", bids, True), ("asks", asks, False)):
        best = sorted(side.items(), reverse=reverse)[:depth]
        assert book[name] == [[p / 100, q / 1000] for p, q in best]


async def test_every_endpoint(settings: Settings, exchange: FakeExchange) -> None:
    async with running(settings) as api:
        await asyncio.sleep(1.5)
        for depth in (1, 7, 1000):
            book = await api.get(f"/api/orderbook/current?symbol={SYMBOL}&depth={depth}")
            assert book["state"] == "LIVE" and book["valid"] and book["data_age_ms"] < 500
            assert_true_book(exchange, book, depth)

        analytics = await api.get("/api/analytics/current")
        assert analytics["metrics"]["book"]["spread"] > 0

        trades = (await api.get("/api/trades/recent?limit=5"))["trades"]
        ids = [t["id"] for t in trades]
        assert len(ids) == 5 and ids == list(range(ids[0], ids[0] + 5))
        assert trades[0]["qty"] == 0.5 and trades[0]["side"] == "sell"

        points = (await api.get("/api/analytics/history"))["points"]
        assert points and points[-1]["mid"] is not None
        later = await api.get(f"/api/analytics/history?since_us={points[-1]['ts_us'] + 1}")
        assert all(p["ts_us"] > points[-1]["ts_us"] for p in later["points"])

        assert (await api.get("/api/health"))["status"] == "ok"
        config = await api.get("/api/config")
        assert config["symbols"][0]["price_decimals"] == 2 and config["heatmap"]["column_ms"] == 250
        status = await api.get("/api/market/status")
        assert status["symbols"][0]["engine"]["events_applied"] > 0

        sessions = (await api.get("/api/sessions"))["sessions"]
        assert [s["status"] for s in sessions] == ["recording"]
        detail = await api.get(f"/api/sessions/{sessions[0]['session_id']}")
        assert detail["metadata"]["symbol"] == SYMBOL


async def test_heat_map_columns(settings: Settings) -> None:
    async with running(settings) as api:
        async with api.ws("heatmap") as ws:
            live = b""
            while len(live) == 0 or len(columns(live)) < 4:
                message = await ws.receive(timeout=5)
                live += message.data if isinstance(message.data, bytes) else b""
        stored = columns(await api.get("/api/heatmap"))
        by_index = {c["index"]: repr(c) for c in stored}
        assert [by_index[c["index"]] for c in columns(live)] == [repr(c) for c in columns(live)]
        assert [c["index"] for c in stored] == sorted(by_index)
        for column in stored:
            assert column["version"] == 1 and column["length"] % 8 == 0
            assert 0 < column["end"] - column["start"] <= 250.001
            assert abs(column["end"] / 1000 - time.time()) < 10
            assert 90 < column["bid"] < column["ask"] < 110
            # The rows reach the best prices, and hold displayed quantity.
            top = column["bid_low"] + column["bid_rows"] * column["bin"]
            assert top > column["bid"] and column["ask_low"] <= column["ask"]
            assert max(q for q in column["bid_peak"] if q == q) > 0
        cut = stored[1]["index"]
        after = columns(await api.get(f"/api/heatmap?after_index={cut}"))
        assert after[0]["index"] == stored[2]["index"]
        assert len(columns(await api.get("/api/heatmap?limit=2"))) == 2


def test_a_column_is_laid_out_as_documented() -> None:
    cells = struct.pack("<10f", 1, 2, 3, 4, 5, 6, 7, 8, 9, 10)
    column = SimpleNamespace(
        index=7, start_ns=1_000_000, end_ns=251_000_000, bin_ticks=5, best_bid=1004, best_ask=1006,
        bid_first_bin=199, bid_rows=2, ask_first_bin=201, ask_rows=3, cells=lambda lot: cells,
    )  # fmt: skip
    encoded = encode(column, 2, 3, wall_offset_ns=2_000_000)
    (got,) = columns(encoded.data)
    assert encoded.index == got["index"] == 7
    assert (got["start"], got["end"]) == (3, 253)
    assert (got["bin"], got["bid_low"], got["ask_low"]) == (0.05, 9.95, 10.05)
    assert (got["bid"], got["ask"]) == (10.04, 10.06)
    assert (got["bid_avg"], got["bid_peak"]) == ((1, 2), (3, 4))
    assert (got["ask_avg"], got["ask_peak"]) == ((5, 6, 7), (8, 9, 10))


@pytest.mark.parametrize(
    ("path", "status"),
    [
        ("/api/orderbook/current?symbol=NOSUCH", 404),
        ("/api/orderbook/current?symbol=bad-name", 422),
        ("/api/orderbook/current?depth=0", 422),
        ("/api/orderbook/current?depth=1001", 422),
        ("/api/trades/recent?limit=-1", 422),
        ("/api/analytics/history?limit=x", 422),
        ("/api/liquidity/events?type=SPOOFING", 422),
        ("/api/heatmap?symbol=NOSUCH", 404),
        ("/api/market/status?symbol=NOSUCH", 404),
        ("/api/sessions/20260101T000000Z-binance-TESTUSDT-abcdef", 404),
        ("/api/sessions/..%2F..%2Fsecret", 404),
        ("/api/sessions/not-a-session", 422),
        ("/api/nothing", 404),
    ],
)
async def test_bad_requests(settings: Settings, path: str, status: int) -> None:
    async with running(settings) as api:
        assert "detail" in await api.get(path, status)


async def test_recordings_on_disk(settings: Settings) -> None:
    def write(name: str, text: str) -> None:
        directory = settings.data_dir / name
        directory.mkdir(parents=True)
        (directory / "session.json").write_text(text)

    old, broken = "20200101T000000Z-binance-OLDUSDT-00000a", "20200102T000000Z-binance-X1-00000b"
    async with running(settings) as api:
        recorded = await api.get(f"/api/sessions/{api.feed.session_id}")
        meta = recorded["metadata"] | {"session_id": old, "status": "complete"}
        write(old, json.dumps(meta | {"summary": {"records": 12}}))
        write(broken, "{")
        write("notes", "{}")
        found = await api.get("/api/sessions")
        assert [s["session_id"] for s in found["sessions"]] == [api.feed.session_id, old]
        assert found["unreadable"] == 1 and found["sessions"][1]["records"] == 12
        assert len((await api.get("/api/sessions?limit=1"))["sessions"]) == 1
        assert "cannot be read" in (await api.get(f"/api/sessions/{broken}", 500))["detail"]


def test_a_session_id_cannot_leave_the_data_directory(tmp_path: Path) -> None:
    data, outside = tmp_path / "data", tmp_path / "outside"
    data.mkdir()
    outside.mkdir()
    (outside / "session.json").write_text("{}")
    for name in ("../outside", str(outside), "."):
        assert read_session(data, name) is None


async def test_browser_pages_need_to_be_allowed(settings: Settings) -> None:
    async with running(settings) as api:
        for origin, allowed in (("http://localhost:5173", True), ("https://evil.example", False)):
            async with api.http.get(api.url + "/api/config", headers={"Origin": origin}) as got:
                assert (got.headers.get("Access-Control-Allow-Origin") == origin) is allowed


@pytest.mark.parametrize(
    "change",
    [
        {"api_port": 70_000},
        {"book_interval_ms": 150},
        {"heatmap": {"bin_bps": -1}},
        {"heatmap": {"nonsense": 1}},
        {"symbols": ["BTCUSDT", "BTCUSDT"]},
    ],
)
def test_bad_settings(change: dict) -> None:
    with pytest.raises(ValidationError):
        Settings(**change)


def test_settings_from_the_environment(monkeypatch: pytest.MonkeyPatch) -> None:
    monkeypatch.setenv("OBL_API_ORIGINS", "http://a.test, http://b.test")
    monkeypatch.setenv("OBL_HEATMAP", '{"column_ms": 500}')
    settings = Settings.from_env()
    assert settings.api_origins == ["http://a.test", "http://b.test"]
    assert settings.heatmap == {"column_ms": 500}


async def test_the_built_interface_is_served_if_present(settings: Settings, tmp_path: Path) -> None:
    async with running(settings) as api:
        await api.get("/", 404)
    (tmp_path / "ui").mkdir()
    (tmp_path / "ui" / "index.html").write_text("<title>ui</title>")
    async with running(settings.model_copy(update={"ui_dir": tmp_path / "ui"})) as api:
        assert await api.get("/") == b"<title>ui</title>"
        assert (await api.get("/api/health"))["status"] == "ok"
        assert "detail" in await api.get("/api/nothing", 404)


def test_schemas_refuse_unknown_fields() -> None:
    with pytest.raises(ValidationError):
        schemas.Gap.model_validate({"type": "gap", "missed_messages": 1, "extra": 1})
