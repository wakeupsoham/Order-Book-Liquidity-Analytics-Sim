"""A local exchange with a known true book, speaking Binance's wire format over
real sockets, that can misbehave on demand."""

from __future__ import annotations

import asyncio
import json
import random
import time
from collections import deque

from aiohttp import WSMsgType, web

SYMBOL = "TESTUSDT"
PRICE_DECIMALS = 2
QTY_DECIMALS = 3

Side = dict[int, int]


def _price(ticks: int) -> str:
    return f"{ticks // 100}.{ticks % 100:02d}000000"


def _qty(lots: int) -> str:
    return f"{lots // 1000}.{lots % 1000:03d}00000"


def _pairs(side: Side) -> list[list[str]]:
    return [[_price(p), _qty(q)] for p, q in side.items()]


class FakeExchange:
    def __init__(self, seed: int = 1, interval_s: float = 0.005) -> None:
        self._rng = random.Random(seed)
        self._interval = interval_s
        self._centre = 10_000
        self._id = 1_000
        self._trade_id = 0
        self.bids: Side = {self._centre - i: self._rng.randint(1, 5000) for i in range(1, 61)}
        self.asks: Side = {self._centre + i: self._rng.randint(1, 5000) for i in range(1, 61)}
        self.history: dict[int, tuple[Side, Side]] = {}
        self._remember()

        self.clients: list[web.WebSocketResponse] = []
        self.connections = 0
        self.snapshots_served = 0
        # Faults. Counters apply to the next N events or requests.
        self.drop = 0
        self.duplicate = 0
        self.swap = 0
        self.stalled = False
        self.refuse_connections = 0
        self.snapshot_responses: deque[web.Response] = deque()
        self.snapshot_delay_s = 0.0
        self.corrupt_snapshots = 0
        self._held: str | None = None
        self.lag_first_client = 0
        """Deliver this many batches late to the oldest connection only."""
        self._late: deque[list[str]] = deque()

        self._runner: web.AppRunner | None = None
        self._task: asyncio.Task[None] | None = None
        self.port = 0

    @property
    def ws_url(self) -> str:
        return f"ws://127.0.0.1:{self.port}"

    @property
    def rest_url(self) -> str:
        return f"http://127.0.0.1:{self.port}"

    async def start(self) -> None:
        app = web.Application()
        app.router.add_get("/stream", self._stream)
        app.router.add_get("/api/v3/depth", self._depth)
        app.router.add_get("/api/v3/exchangeInfo", self._info)
        app.router.add_get("/api/v3/time", self._time)
        self._runner = web.AppRunner(app, shutdown_timeout=0.1)
        await self._runner.setup()
        site = web.TCPSite(self._runner, "127.0.0.1", 0)
        await site.start()
        self.port = self._runner.addresses[0][1]
        self._task = asyncio.create_task(self._publish())

    async def stop(self) -> None:
        assert self._task and self._runner
        self._task.cancel()
        await self.disconnect_all()
        await self._runner.cleanup()

    async def disconnect_all(self) -> None:
        clients, self.clients = self.clients, []
        await asyncio.gather(*(c.close() for c in clients), return_exceptions=True)

    async def send_raw(self, text: str) -> None:
        for client in list(self.clients):
            await client.send_str(text)

    # --- Market ------------------------------------------------------------

    def _remember(self) -> None:
        self.history[self._id] = (dict(self.bids), dict(self.asks))

    def _advance(self) -> dict[str, object]:
        rng = self._rng
        first = self._id + 1
        self._id += rng.randint(1, 5)
        self._centre += rng.randint(-1, 1)
        bids: Side = {p: 0 for p in self.bids if p >= self._centre}
        asks: Side = {p: 0 for p in self.asks if p <= self._centre}
        for _ in range(rng.randint(1, 6)):
            qty = 0 if rng.random() < 0.25 else rng.randint(1, 5000)
            offset = rng.randint(1, 60)
            if rng.random() < 0.5:
                bids[self._centre - offset] = qty
            else:
                asks[self._centre + offset] = qty
        for side, changes in ((self.bids, bids), (self.asks, asks)):
            for price, qty in changes.items():
                if qty:
                    side[price] = qty
                else:
                    side.pop(price, None)
        self._remember()
        return {
            "e": "depthUpdate",
            "E": time.time_ns() // 1000,
            "s": SYMBOL,
            "U": first,
            "u": self._id,
            "b": _pairs(bids),
            "a": _pairs(asks),
        }

    def _other_messages(self) -> list[str]:
        now = time.time_ns() // 1000
        self._trade_id += 1
        bid, ask = max(self.bids), min(self.asks)
        trade = {
            "e": "aggTrade", "E": now, "s": SYMBOL, "a": self._trade_id, "p": _price(bid),
            "q": "0.500", "f": self._trade_id, "l": self._trade_id, "T": now, "m": True, "M": True,
        }  # fmt: skip
        quote = {
            "u": self._id, "s": SYMBOL, "b": _price(bid), "B": _qty(self.bids[bid]),
            "a": _price(ask), "A": _qty(self.asks[ask]),
        }  # fmt: skip
        prefix = SYMBOL.lower()
        return [
            json.dumps({"stream": f"{prefix}@aggTrade", "data": trade}),
            json.dumps({"stream": f"{prefix}@bookTicker", "data": quote}),
        ]

    async def _publish(self) -> None:
        while True:
            await asyncio.sleep(self._interval)
            event = json.dumps({"stream": f"{SYMBOL.lower()}@depth@100ms", "data": self._advance()})
            out: list[str] = []
            if self.stalled:
                continue
            if self.drop:
                self.drop -= 1
            elif self.swap:
                self.swap -= 1
                self._held = event
            else:
                out.append(event)
                if self._held is not None:
                    out.append(self._held)
                    self._held = None
                if self.duplicate:
                    self.duplicate -= 1
                    out.append(event)
            out += self._other_messages()
            for index, client in enumerate(list(self.clients)):
                batch = self._delay(out) if index == 0 else out
                try:
                    for text in batch:
                        await client.send_str(text)
                except ConnectionError:
                    if client in self.clients:
                        self.clients.remove(client)

    def _delay(self, out: list[str]) -> list[str]:
        self._late.append(out)
        ready: list[str] = []
        while len(self._late) > self.lag_first_client:
            ready += self._late.popleft()
        return ready

    # --- Handlers ----------------------------------------------------------

    async def _stream(self, request: web.Request) -> web.StreamResponse:
        if self.refuse_connections:
            self.refuse_connections -= 1
            return web.Response(status=503)
        ws = web.WebSocketResponse()
        await ws.prepare(request)
        self.connections += 1
        self.clients.append(ws)
        async for message in ws:
            if message.type is WSMsgType.ERROR:
                break
        if ws in self.clients:
            self.clients.remove(ws)
        return ws

    async def _depth(self, request: web.Request) -> web.Response:
        if self.snapshot_responses:
            return self.snapshot_responses.popleft()
        body = {
            "lastUpdateId": self._id,
            "bids": _pairs(dict(sorted(self.bids.items(), reverse=True))),
            "asks": _pairs(dict(sorted(self.asks.items()))),
        }
        if self.corrupt_snapshots:
            self.corrupt_snapshots -= 1
            body["bids"][0][1] = _qty(9_999_999)
        if self.snapshot_delay_s:
            await asyncio.sleep(self.snapshot_delay_s)
        self.snapshots_served += 1
        return web.json_response(body)

    async def _info(self, request: web.Request) -> web.Response:
        filters = [
            {"filterType": "PRICE_FILTER", "tickSize": "0.01000000"},
            {"filterType": "LOT_SIZE", "stepSize": "0.00100000"},
        ]
        return web.json_response(
            {"symbols": [{"symbol": SYMBOL, "status": "TRADING", "filters": filters}]}
        )

    async def _time(self, request: web.Request) -> web.Response:
        return web.json_response({"serverTime": time.time_ns() // 1_000_000})
