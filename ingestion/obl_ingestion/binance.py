"""Binance Spot wire formats, normalization and the public REST client.

Everything Binance-specific lives here, so another venue is another module.
"""

from __future__ import annotations

import json
import time
from collections import deque
from collections.abc import Callable
from dataclasses import dataclass
from typing import Annotated, Any

import aiohttp
from obl_engine import Levels, decimals_from_increment
from pydantic import BaseModel, ConfigDict, Field, ValidationError

from .instrument import Instrument
from .records import Kind, Record

VENUE = "binance"
MAX_REST_BYTES = 8 * 1024 * 1024
MAX_LEVELS_PER_MESSAGE = 20_000
_DETAIL_CHARS = 500

_Pair = Annotated[list[str], Field(min_length=2, max_length=2)]
_Pairs = Annotated[list[_Pair], Field(max_length=MAX_LEVELS_PER_MESSAGE)]


class _Wire(BaseModel):
    # Strict: "5" is not an int and 1 is not a bool. Unknown fields are allowed
    # because exchanges add them without notice.
    model_config = ConfigDict(strict=True, extra="ignore")


class _Depth(_Wire):
    event_time: int = Field(alias="E")
    symbol: str = Field(alias="s")
    first_id: int = Field(alias="U", ge=0)
    last_id: int = Field(alias="u", ge=0)
    bids: _Pairs = Field(alias="b")
    asks: _Pairs = Field(alias="a")


class _AggTrade(_Wire):
    event_time: int = Field(alias="E")
    symbol: str = Field(alias="s")
    trade_id: int = Field(alias="a", ge=0)
    price: str = Field(alias="p")
    qty: str = Field(alias="q")
    first_id: int = Field(alias="f")
    last_id: int = Field(alias="l")
    trade_time: int = Field(alias="T")
    buyer_is_maker: bool = Field(alias="m")


class _BookTicker(_Wire):
    update_id: int = Field(alias="u", ge=0)
    symbol: str = Field(alias="s")
    bid_price: str = Field(alias="b")
    bid_qty: str = Field(alias="B")
    ask_price: str = Field(alias="a")
    ask_qty: str = Field(alias="A")


class _Snapshot(_Wire):
    last_update_id: int = Field(alias="lastUpdateId", ge=0)
    bids: _Pairs
    asks: _Pairs


class ServerShutdown:
    """The exchange announced that it will close this connection soon."""


def stream_path(symbol: str) -> str:
    s = symbol.lower()
    streams = f"{s}@depth@100ms/{s}@aggTrade/{s}@bookTicker"
    return f"/stream?streams={streams}&timeUnit=MICROSECOND"


class Normalizer:
    """Turns raw messages into records. Never raises on bad input.

    A bad depth message becomes DEPTH_REJECTED, because an update is now missing
    and the book must be rebuilt. So does a message too broken to identify: it
    might have been depth. A bad trade or quote only becomes REJECTED.
    """

    def __init__(self, instrument: Instrument) -> None:
        self._instrument = instrument

    def message(
        self, text: str | bytes, wall_us: int, mono_ns: int, conn_id: int
    ) -> Record | ServerShutdown:
        stream = ""
        try:
            envelope = json.loads(text)
            stream = envelope["stream"]
            data = envelope["data"]
            if stream == "!serverShutdown":
                return ServerShutdown()
            suffix = stream.split("@", 1)[1]
            if suffix == "depth@100ms":
                return self._depth(data, wall_us, mono_ns, conn_id)
            if suffix == "aggTrade":
                return self._trade(data, wall_us, mono_ns, conn_id)
            if suffix == "bookTicker":
                return self._book_ticker(data, wall_us, mono_ns, conn_id)
            raise ValueError(f"unexpected stream {stream[:60]!r}")
        # RecursionError: deeply nested JSON. The rest: wrong shapes and values.
        except (ValueError, KeyError, TypeError, AttributeError, IndexError, RecursionError) as exc:
            harmless = isinstance(stream, str) and stream.endswith(("@aggTrade", "@bookTicker"))
            raw = text if isinstance(text, str) else text.decode("utf-8", "replace")
            return Record(
                kind=Kind.REJECTED if harmless else Kind.DEPTH_REJECTED,
                recv_wall_us=wall_us,
                recv_mono_ns=mono_ns,
                conn_id=conn_id,
                detail=f"{_summarize(exc)} | {raw[:_DETAIL_CHARS]}",
            )

    def snapshot(
        self, body: bytes, limit: int, request_id: int, wall_us: int, mono_ns: int
    ) -> Record:
        """Raises ValueError if the body is not a usable snapshot."""
        snap = _Snapshot.model_validate_json(body)
        return Record(
            kind=Kind.SNAPSHOT,
            recv_wall_us=wall_us,
            recv_mono_ns=mono_ns,
            request_id=request_id,
            last_id=snap.last_update_id,
            snapshot_limit=limit,
            bids=self._levels(snap.bids),
            asks=self._levels(snap.asks),
        )

    def _levels(self, pairs: list[list[str]]) -> Levels:
        return Levels.from_strings(
            pairs, self._instrument.price_decimals, self._instrument.qty_decimals
        )

    def _quote(self, price: str, qty: str) -> Levels:
        side = self._levels([[price, qty]])
        # A side with no quote is sent as zeros; an absent level is clearer.
        return Levels.from_ints([], []) if side.prices[0] == 0 else side

    def _check_symbol(self, symbol: str) -> None:
        if symbol != self._instrument.symbol:
            raise ValueError(f"symbol {symbol[:20]!r} on a {self._instrument.symbol} stream")

    def _depth(self, data: Any, wall_us: int, mono_ns: int, conn_id: int) -> Record:
        d = _Depth.model_validate(data)
        self._check_symbol(d.symbol)
        return Record(
            kind=Kind.DEPTH,
            recv_wall_us=wall_us,
            recv_mono_ns=mono_ns,
            exchange_ts_us=d.event_time,
            conn_id=conn_id,
            first_id=d.first_id,
            last_id=d.last_id,
            bids=self._levels(d.bids),
            asks=self._levels(d.asks),
        )

    def _trade(self, data: Any, wall_us: int, mono_ns: int, conn_id: int) -> Record:
        t = _AggTrade.model_validate(data)
        self._check_symbol(t.symbol)
        level = self._levels([[t.price, t.qty]])
        price, qty = level.prices[0], level.qtys[0]
        if price <= 0 or qty <= 0:
            raise ValueError("trade price and quantity must be positive")
        return Record(
            kind=Kind.TRADE,
            recv_wall_us=wall_us,
            recv_mono_ns=mono_ns,
            exchange_ts_us=t.event_time,
            conn_id=conn_id,
            trade_id=t.trade_id,
            price=price,
            qty=qty,
            first_id=t.first_id,
            last_id=t.last_id,
            trade_ts_us=t.trade_time,
            buyer_is_maker=t.buyer_is_maker,
        )

    def _book_ticker(self, data: Any, wall_us: int, mono_ns: int, conn_id: int) -> Record:
        q = _BookTicker.model_validate(data)
        self._check_symbol(q.symbol)
        return Record(
            kind=Kind.BOOK_TICKER,
            recv_wall_us=wall_us,
            recv_mono_ns=mono_ns,
            conn_id=conn_id,
            last_id=q.update_id,
            bids=self._quote(q.bid_price, q.bid_qty),
            asks=self._quote(q.ask_price, q.ask_qty),
        )


def _summarize(exc: Exception) -> str:
    if isinstance(exc, ValidationError):
        first = exc.errors(include_url=False, include_input=False)[0]
        return f"{'.'.join(map(str, first['loc']))}: {first['msg']}"
    return f"{type(exc).__name__}: {exc}"


# --- REST ------------------------------------------------------------------


class RestError(Exception):
    """A request failed or was withheld. The caller decides whether to retry."""


class RequestBudget:
    """Keeps our request weight below a ceiling in any 60 s window.

    Binance bans by IP, so one instance must be shared by every symbol.
    """

    WINDOW_S = 60.0

    def __init__(self, max_weight: int, clock: Callable[[], float] = time.monotonic) -> None:
        self._max = max_weight
        self._clock = clock
        self._spent: deque[tuple[float, int]] = deque()
        self._blocked_until = float("-inf")

    def spend(self, weight: int) -> None:
        now = self._clock()
        if now < self._blocked_until:
            raise RestError(f"rate limited for another {self._blocked_until - now:.0f} s")
        while self._spent and self._spent[0][0] <= now - self.WINDOW_S:
            self._spent.popleft()
        if sum(w for _, w in self._spent) + weight > self._max:
            raise RestError("local request budget exhausted")
        self._spent.append((now, weight))

    def block(self, seconds: float) -> None:
        self._blocked_until = max(self._blocked_until, self._clock() + seconds)


def depth_weight(limit: int) -> int:
    for ceiling, weight in ((100, 5), (500, 25), (1000, 50), (5000, 250)):
        if limit <= ceiling:
            return weight
    return 500


@dataclass(slots=True, frozen=True)
class ClockOffset:
    """Estimated exchange clock minus local clock, with its error bound."""

    offset_us: int
    uncertainty_us: int


class RestClient:
    def __init__(
        self,
        http: aiohttp.ClientSession,
        base_url: str,
        budget: RequestBudget,
        timeout_s: float = 10.0,
    ) -> None:
        self._http = http
        self._base = base_url.rstrip("/")
        self._budget = budget
        self._timeout = aiohttp.ClientTimeout(total=timeout_s)

    async def depth(self, symbol: str, limit: int) -> bytes:
        params = {"symbol": symbol, "limit": str(limit)}
        return await self._get("/api/v3/depth", params, depth_weight(limit))

    async def instrument(self, symbol: str) -> Instrument:
        body = await self._get("/api/v3/exchangeInfo", {"symbol": symbol}, 20)
        try:
            info = next(s for s in json.loads(body)["symbols"] if s["symbol"] == symbol)
            filters = {f["filterType"]: f for f in info["filters"]}
            price_decimals = decimals_from_increment(filters["PRICE_FILTER"]["tickSize"])
            qty_decimals = decimals_from_increment(filters["LOT_SIZE"]["stepSize"])
        except (ValueError, KeyError, TypeError, StopIteration) as exc:
            raise RestError(f"unusable exchangeInfo for {symbol}: {exc!r}") from exc
        if info.get("status") != "TRADING":
            raise RestError(f"{symbol} is not trading (status {info.get('status')})")
        return Instrument(VENUE, symbol, price_decimals, qty_decimals)

    async def clock_offset(self) -> ClockOffset:
        """Assumes the server read its clock midway through the round trip."""
        before = time.time_ns()
        body = await self._get("/api/v3/time", {}, 1)
        after = time.time_ns()
        try:
            server_us = int(json.loads(body)["serverTime"]) * 1000
        except (ValueError, KeyError, TypeError) as exc:
            raise RestError(f"unusable server time: {exc!r}") from exc
        # +500: the server truncates to milliseconds.
        return ClockOffset(
            offset_us=server_us + 500 - (before + after) // 2000,
            uncertainty_us=(after - before) // 2000 + 500,
        )

    async def _get(self, path: str, params: dict[str, str], weight: int) -> bytes:
        self._budget.spend(weight)
        try:
            async with self._http.get(
                self._base + path, params=params, timeout=self._timeout
            ) as resp:
                if resp.status in (418, 429):
                    wait = _retry_after(resp.headers.get("Retry-After"))
                    self._budget.block(wait)
                    raise RestError(f"HTTP {resp.status}: rate limited for {wait:.0f} s")
                if resp.status != 200:
                    raise RestError(
                        f"HTTP {resp.status} from {path} {params.get('symbol', '')}".rstrip()
                    )
                body = bytearray()
                async for chunk in resp.content.iter_chunked(65536):
                    body += chunk
                    if len(body) > MAX_REST_BYTES:
                        raise RestError(f"response from {path} is too large")
                return bytes(body)
        except (TimeoutError, aiohttp.ClientError, OSError) as exc:
            raise RestError(f"{type(exc).__name__} on {path}: {exc}") from exc


def _retry_after(value: str | None) -> float:
    try:
        return max(1.0, float(value)) if value is not None else 60.0
    except ValueError:
        return 60.0
