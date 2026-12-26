"""The WebSocket streams, including clients and exchanges that misbehave."""

from __future__ import annotations

import asyncio
import json
import socket
import time

import aiohttp
import pytest
from conftest import Client, running
from fake_exchange import SYMBOL, FakeExchange
from obl_backend import schemas, server
from obl_ingestion.settings import Settings
from test_api import assert_true_book


async def next_json(ws: aiohttp.ClientWebSocketResponse) -> dict:
    message = await ws.receive(timeout=5)
    assert message.type is aiohttp.WSMsgType.TEXT, message
    return json.loads(message.data)


async def silent_client(api: Client, channel: str) -> socket.socket:
    """Subscribes, then never reads."""
    before = api.server.market.hub.clients
    sock = socket.socket()
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 4096)
    sock.setblocking(False)
    loop = asyncio.get_running_loop()
    await loop.sock_connect(sock, ("127.0.0.1", api.port))
    request = (
        f"GET /ws/{channel} HTTP/1.1\r\nHost: x\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
        "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nSec-WebSocket-Version: 13\r\n\r\n"
    )
    await loop.sock_sendall(sock, request.encode())
    await api.until(lambda: api.server.market.hub.clients == before + 1)
    return sock


async def test_books_are_true_and_paced(settings: Settings, exchange: FakeExchange) -> None:
    async with running(settings) as api, api.ws("orderbook") as ws, api.ws("orderbook") as other:
        await next_json(ws)
        started = time.monotonic()
        for _ in range(10):
            book = schemas.OrderBook.model_validate(await next_json(ws))
            assert_true_book(exchange, json.loads(book.model_dump_json()), 20)
        # Ten messages a second, though the exchange sends two hundred updates.
        assert 0.7 < time.monotonic() - started < 2
        assert schemas.OrderBook.model_validate(await next_json(other)).valid


async def test_analytics(settings: Settings) -> None:
    async with running(settings) as api, api.ws("analytics", f"?symbol={SYMBOL}") as ws:
        for _ in range(3):
            message = schemas.Analytics.model_validate(await next_json(ws))
            assert message.metrics.book is not None


async def test_every_trade_arrives_once(settings: Settings) -> None:
    async with running(settings) as api:
        await asyncio.sleep(0.5)
        async with api.ws("trades") as ws:
            first = schemas.Trades.model_validate(await next_json(ws))
            assert first.snapshot
            ids = [t.id for t in first.trades]
            heartbeats = 0
            deadline = time.monotonic() + 10
            while len(ids) < 300 or not heartbeats:
                assert time.monotonic() < deadline
                message = await next_json(ws)
                if message["type"] == "heartbeat":
                    schemas.Heartbeat.model_validate(message)
                    heartbeats += 1
                else:
                    batch = schemas.Trades.model_validate(message)
                    assert not batch.snapshot
                    ids += [t.id for t in batch.trades]
        assert ids == list(range(ids[0], ids[0] + len(ids)))


async def test_a_stale_book_is_never_sent_as_live(
    settings: Settings, exchange: FakeExchange
) -> None:
    async with (
        running(settings) as api,
        api.ws("orderbook") as books,
        api.ws("trades") as trades,
    ):
        exchange.stalled = True
        while (book := await next_json(books))["valid"]:
            assert book["state"] == "LIVE" and book["bids"]
        assert book["state"] == "STALE" and book["bids"] == book["asks"] == []
        assert book["data_age_ms"] >= 500
        async with asyncio.timeout(5):
            while (beat := await next_json(trades))["type"] != "heartbeat" or beat["valid"]:
                pass  # the quiet channel reports it too
        health = await api.get("/api/health", 503)
        assert health["status"] == "degraded"
        assert (await api.get("/api/orderbook/current"))["bids"] == []
        assert (await api.get("/api/analytics/current"))["metrics"]["book"] is None

        exchange.stalled = False
        async with asyncio.timeout(10):
            while not (book := await next_json(books))["valid"]:
                assert book["bids"] == []
        assert_true_book(exchange, book, 20)


async def test_a_slow_client_loses_messages_and_delays_nobody(settings: Settings) -> None:
    async with running(settings) as api:
        hub = api.server.market.hub
        sock = await silent_client(api, "trades")
        async with api.ws("trades") as ws:
            assert (await next_json(ws))["snapshot"]
            big = json.dumps({"type": "test", "padding": "x" * 50_000})
            received = 0
            for _ in range(200):
                hub.publish("trades", SYMBOL, big)
                while (await next_json(ws))["type"] != "test":
                    pass
                received += 1
            assert received == 200
            assert 0 < hub.dropped < 200  # all of them from the slow client

            # Once it reads again it is told what it missed.
            data = b""
            loop = asyncio.get_running_loop()
            async with asyncio.timeout(5):
                while b'{"type": "gap"' not in data[:-100]:
                    data += await loop.sock_recv(sock, 1 << 20)
            at = data.index(b'{"type": "gap"')
            missed = json.loads(data[at : data.index(b"}", at) + 1])["missed_messages"]
            assert missed == hub.dropped
        sock.close()


async def test_a_client_that_never_reads_is_dropped(
    settings: Settings, monkeypatch: pytest.MonkeyPatch
) -> None:
    monkeypatch.setattr(server, "_PING_S", 0.5)
    monkeypatch.setattr(server, "_ABORT_AFTER_S", 0.2)
    async with running(settings) as api:
        hub = api.server.market.hub
        async with api.ws("trades") as healthy:

            async def read() -> None:
                async for _ in healthy:
                    pass

            reader = asyncio.create_task(read())
            sock = await silent_client(api, "trades")
            for _ in range(100):
                hub.publish("trades", SYMBOL, "x" * 50_000)
                await asyncio.sleep(0)
            assert hub.clients == 2
            await api.until(lambda: hub.clients == 1)
            await api.until(lambda: len(api.server.uvicorn.server_state.connections) <= 2)
            await asyncio.sleep(1.5)  # longer than a silent client is given
            assert hub.clients == 1 and not reader.done()
            reader.cancel()
        sock.close()


async def test_limits_and_refusals(settings: Settings) -> None:
    async def refusal(ws: aiohttp.ClientWebSocketResponse) -> tuple[str, int | None]:
        while (message := await ws.receive(timeout=5)).type is aiohttp.WSMsgType.TEXT:
            last = json.loads(message.data)
        assert last["type"] == "error"
        return last["detail"], ws.close_code

    settings = settings.model_copy(update={"api_max_clients": 2})
    async with running(settings) as api:
        hub = api.server.market.hub
        async with api.ws("trades"), api.ws("orderbook") as second:
            async with api.ws("analytics") as third:
                assert await refusal(third) == ("too many clients", 1013)
            await second.close()
            await api.until(lambda: hub.clients == 1)
            async with api.ws("analytics") as again:
                assert (await next_json(again))["type"] == "analytics"
        async with api.ws("orderbook", "?symbol=NOSUCH") as ws:
            assert await refusal(ws) == ("symbol is not being captured", 1008)
        async with api.ws("orderbook") as ws:
            await ws.send_str("hello")
            assert await refusal(ws) == ("this stream does not accept messages", 1003)
        for origin in ("https://evil.example", "null"):
            with pytest.raises(aiohttp.WSServerHandshakeError) as refused:
                async with api.ws("orderbook", origin=origin):
                    pass
            assert refused.value.status == 403
        for origin in ("http://localhost:5173", api.url):
            async with api.ws("orderbook", origin=origin) as ws:
                assert (await next_json(ws))["valid"]
        await api.until(lambda: hub.clients == 0)


async def test_clients_that_come_and_go_leave_nothing_behind(settings: Settings) -> None:
    async with running(settings) as api:

        async def visit(channel: str) -> None:
            async with api.ws(channel) as ws:
                await ws.receive(timeout=5)

        channels = ("orderbook", "analytics", "trades", "liquidity-events", "heatmap")
        for _ in range(5):
            await asyncio.gather(*(visit(c) for c in channels for _ in range(4)))
        await api.until(lambda: api.server.market.hub.clients == 0)
        await api.until(lambda: not api.server.uvicorn.server_state.tasks)
        assert api.server.market.hub.counts(SYMBOL) == {}


async def test_every_event_arrives_once_and_can_be_queried(settings: Settings) -> None:
    detector = {"baseline_s": 10, "warmup_s": 1, "wall_persistence_ms": 300}
    settings = settings.model_copy(update={"analytics": {"detector": detector}})
    async with running(settings) as api, api.ws("liquidity-events") as early:
        assert (await next_json(early))["events"] == []
        await api.until(lambda: len(api.feed.events) >= 4, 15)
        async with api.ws("liquidity-events") as late:
            first = schemas.LiquidityEvents.model_validate(await next_json(late))
            assert first.snapshot and len(first.events) >= 4
        seen: list[int] = []
        while len(seen) < len(first.events):
            message = await next_json(early)
            if message["type"] != "heartbeat":
                batch = schemas.LiquidityEvents.model_validate(message)
                seen += [e.id for e in batch.events]
        assert seen == list(range(len(seen)))

        everything = (await api.get("/api/liquidity/events?limit=5000"))["events"]
        kind = everything[0]["type"]
        found = (await api.get(f"/api/liquidity/events?type={kind}&limit=5000"))["events"]
        assert found[0] == everything[0] and {e["type"] for e in found} == {kind}
        after = (await api.get("/api/liquidity/events?after_id=1&limit=5000"))["events"]
        assert after[0]["id"] == 2
        newest = (await api.get("/api/liquidity/events?limit=1"))["events"]
        assert len(newest) == 1 and newest[0]["id"] >= everything[-1]["id"]
        assert (await api.get("/api/liquidity/events?bucket_ticks=999"))["events"] == []
