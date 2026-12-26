"""HTTP and WebSocket endpoints.

Every handler that touches a feed is `async`: the engine has one owner, the event
loop. FastAPI would run a plain function on another thread.
"""

from __future__ import annotations

import asyncio
import time
from collections.abc import Callable
from contextlib import AbstractAsyncContextManager
from typing import Annotated
from urllib.parse import urlsplit

from fastapi import FastAPI, HTTPException, Path, Query, Response, WebSocket, WebSocketDisconnect
from fastapi.middleware.cors import CORSMiddleware
from fastapi.staticfiles import StaticFiles
from obl_ingestion.journal import JournalError
from obl_ingestion.replay import analytics_config, config_to_dict, heatmap_config
from obl_ingestion.settings import Settings

from . import schemas
from .feed import SymbolFeed, newest
from .hub import Channel, Hub, HubFull, Mailbox
from .sessions import SESSION_ID, list_sessions, read_session

CHANNELS: tuple[Channel, ...] = ("orderbook", "analytics", "trades", "liquidity-events", "heatmap")

# WebSocket close codes.
_NOT_ACCEPTED = 1003
_POLICY = 1008
_TRY_LATER = 1013

Symbol = Annotated[str | None, Query(pattern="^[A-Z0-9]{2,20}$")]
Lifespan = Callable[[FastAPI], AbstractAsyncContextManager[None]]


class Market:
    """What the endpoints read: one feed per symbol, and the hub."""

    def __init__(self, settings: Settings) -> None:
        self.settings = settings
        self.hub = Hub(settings.api_max_clients)
        self.feeds: dict[str, SymbolFeed] = {}
        self.started = time.monotonic()

    def ordered(self) -> list[SymbolFeed]:
        """In the configured order. Captures become ready in any order."""
        return [self.feeds[s] for s in self.settings.symbols if s in self.feeds]

    def feed(self, symbol: str | None) -> SymbolFeed:
        """By default the first configured symbol. Raises KeyError if unknown."""
        return self.feeds[symbol or self.settings.symbols[0]]


def create_app(market: Market, lifespan: Lifespan | None = None) -> FastAPI:
    settings = market.settings
    app = FastAPI(title="Order Book & Liquidity Analytics", lifespan=lifespan)
    app.add_middleware(CORSMiddleware, allow_origins=settings.api_origins, allow_methods=["GET"])

    def find(symbol: str | None) -> SymbolFeed:
        try:
            return market.feed(symbol)
        except KeyError:
            raise HTTPException(404, f"symbol is not being captured: {symbol}") from None

    # --- System ------------------------------------------------------------

    @app.get("/api/health", responses={503: {"model": schemas.Health}})
    async def health(response: Response) -> schemas.Health:
        """200 if every symbol is LIVE and being recorded, otherwise 503."""
        symbols = []
        for feed in market.ordered():
            status = feed.status()
            symbols.append(
                schemas.SymbolHealth(
                    symbol=feed.symbol,
                    state=status["state"],
                    valid=status["valid"],
                    data_age_ms=status["data_age_ms"],
                    recording=feed.capture.recording,
                )
            )
        ok = bool(symbols) and all(s.valid and s.recording for s in symbols)
        response.status_code = 200 if ok else 503
        return schemas.Health(
            status="ok" if ok else "degraded",
            uptime_s=round(time.monotonic() - market.started, 1),
            symbols=symbols,
        )

    @app.get("/api/config")
    async def config() -> schemas.Config:
        """Settings are fixed while running, because a recording stores the ones it
        was made with. Change them with environment variables."""
        return schemas.Config(
            symbols=[
                schemas.SymbolConfig(
                    symbol=f.symbol,
                    venue=f.capture.instrument.venue,
                    session_id=f.session_id,
                    price_decimals=f.capture.instrument.price_decimals,
                    qty_decimals=f.capture.instrument.qty_decimals,
                )
                for f in market.ordered()
            ],
            book_interval_ms=settings.book_interval_ms,
            analytics_interval_ms=settings.analytics_interval_ms,
            history_s=settings.history_s,
            heatmap_history_s=settings.heatmap_history_s,
            heatmap=config_to_dict(heatmap_config(settings.heatmap)),
            analytics=config_to_dict(analytics_config(settings.analytics)),
        )

    @app.get("/api/market/status")
    async def market_status(symbol: Symbol = None) -> schemas.MarketStatusReport:
        """Counters and latencies, for one symbol or all of them."""
        feeds = [find(symbol)] if symbol else market.ordered()
        return schemas.MarketStatusReport.model_validate(
            {
                "symbols": [
                    {
                        **f.capture.status(),
                        **f.status(),
                        "session_id": f.session_id,
                        "publish_us": f.publish_ns.summary(1_000),
                        "subscribers": market.hub.counts(f.symbol),
                    }
                    for f in feeds
                ],
                "clients": market.hub.clients,
                "dropped_messages": market.hub.dropped,
                "delivery_ms": market.hub.delivery_ns.summary(1_000_000),
            }
        )

    # --- Market data -------------------------------------------------------

    @app.get("/api/orderbook/current")
    async def orderbook(
        symbol: Symbol = None, depth: Annotated[int, Query(ge=1, le=1000)] = 20
    ) -> schemas.OrderBook:
        return schemas.OrderBook.model_validate(find(symbol).orderbook(depth))

    @app.get("/api/trades/recent")
    async def trades(
        symbol: Symbol = None, limit: Annotated[int, Query(ge=1, le=10_000)] = 100
    ) -> schemas.Trades:
        """Oldest first."""
        feed = find(symbol)
        return schemas.Trades.model_validate(
            {**feed.status(), "trades": newest(feed.trades, limit)}
        )

    @app.get("/api/analytics/current")
    async def analytics(symbol: Symbol = None) -> schemas.Analytics:
        return schemas.Analytics.model_validate(find(symbol).analytics())

    @app.get("/api/analytics/history")
    async def history(
        symbol: Symbol = None,
        since_us: Annotated[int, Query(ge=0)] = 0,
        limit: Annotated[int, Query(ge=1, le=10_000)] = 600,
    ) -> schemas.History:
        """One point per second since the server started, oldest first."""
        feed = find(symbol)
        points = [p for p in newest(feed.history, limit) if p["ts_us"] >= since_us]
        return schemas.History.model_validate({**feed.status(), "points": points})

    @app.get("/api/liquidity/events")
    async def events(
        symbol: Symbol = None,
        type: Annotated[list[schemas.EventType] | None, Query()] = None,
        bucket_ticks: Annotated[int | None, Query(ge=1)] = None,
        after_id: Annotated[int, Query(ge=-1)] = -1,
        limit: Annotated[int, Query(ge=1, le=5000)] = 100,
    ) -> schemas.LiquidityEvents:
        """The newest matching events, oldest first. `type` may be repeated."""
        feed = find(symbol)
        found = [
            e
            for e in feed.events
            if e["id"] > after_id
            and (type is None or e["type"] in type)
            and (bucket_ticks is None or e["bucket_ticks"] == bucket_ticks)
        ]
        return schemas.LiquidityEvents.model_validate({**feed.status(), "events": found[-limit:]})

    @app.get(
        "/api/heatmap",
        response_class=Response,
        responses={200: {"content": {"application/octet-stream": {}}}},
    )
    async def heatmap(
        symbol: Symbol = None,
        after_index: Annotated[int | None, Query(ge=0)] = None,
        limit: Annotated[int, Query(ge=1, le=5000)] = 1200,
    ) -> Response:
        """Concatenated binary columns, oldest first. See docs/API.md."""
        body = b"".join(find(symbol).heatmap(after_index, limit))
        return Response(body, media_type="application/octet-stream")

    # --- Recordings --------------------------------------------------------

    @app.get("/api/sessions")
    async def sessions(limit: Annotated[int, Query(ge=1, le=500)] = 50) -> schemas.SessionList:
        found = await asyncio.to_thread(list_sessions, settings.data_dir, limit)
        return schemas.SessionList.model_validate(found)

    @app.get("/api/sessions/{session_id}")
    async def session(
        session_id: Annotated[str, Path(pattern=SESSION_ID)],
    ) -> schemas.SessionDetail:
        try:
            found = await asyncio.to_thread(read_session, settings.data_dir, session_id)
        except JournalError as exc:
            raise HTTPException(500, f"the recording cannot be read: {exc}") from exc
        if found is None:
            raise HTTPException(404, "no such session")
        return schemas.SessionDetail.model_validate(found)

    # --- Streams -----------------------------------------------------------

    def add_stream(channel: Channel) -> None:
        async def endpoint(ws: WebSocket, symbol: str | None = None) -> None:
            await _stream(market, ws, channel, symbol)

        app.add_api_websocket_route(f"/ws/{channel}", endpoint, name=channel)

    for channel in CHANNELS:
        add_stream(channel)

    if (settings.ui_dir / "index.html").is_file():
        app.mount("/", StaticFiles(directory=settings.ui_dir, html=True))
    return app


def _origin_allowed(ws: WebSocket, allowed: list[str]) -> bool:
    """Browsers do not apply CORS to WebSockets, so any page could connect."""
    origin = ws.headers.get("origin")
    if origin is None or origin in allowed:
        return True  # not a browser, or a page we trust
    return urlsplit(origin).netloc == ws.headers.get("host")


async def _refuse(ws: WebSocket, code: int, detail: str) -> None:
    # Said after accepting: browsers hide the reason for a refused handshake.
    await ws.send_text(schemas.Error(detail=detail).model_dump_json())
    await ws.close(code, detail)


async def _stream(market: Market, ws: WebSocket, channel: Channel, symbol: str | None) -> None:
    if not _origin_allowed(ws, market.settings.api_origins):
        await ws.close(_POLICY)  # before accepting: answered with HTTP 403
        return
    await ws.accept()
    try:
        feed = market.feed(symbol)
    except KeyError:
        await _refuse(ws, _POLICY, "symbol is not being captured")
        return
    hub = market.hub
    try:
        box = hub.subscribe(channel, feed.symbol)
    except HubFull:
        await _refuse(ws, _TRY_LATER, "too many clients")
        return
    try:
        # No await since subscribing, so nothing can fall between the two.
        if (first := feed.first_message(channel)) is not None:
            box.put(first)
        sender = asyncio.create_task(_send(ws, box, hub))
        listener = asyncio.create_task(ws.receive())
        try:
            await asyncio.wait({sender, listener}, return_when=asyncio.FIRST_COMPLETED)
        finally:
            sender.cancel()
            listener.cancel()
            sent, heard = await asyncio.gather(sender, listener, return_exceptions=True)
        if isinstance(heard, dict) and heard["type"] == "websocket.receive":
            await _refuse(ws, _NOT_ACCEPTED, "this stream does not accept messages")
        elif isinstance(sent, Exception):
            raise sent
    except WebSocketDisconnect:
        pass  # the client left while a message was being sent
    finally:
        hub.unsubscribe(channel, feed.symbol, box)


async def _send(ws: WebSocket, box: Mailbox, hub: Hub) -> None:
    """Waits whenever the client reads slowly; meanwhile its mailbox overflows."""
    while True:
        message, published = await box.get()
        if isinstance(message, bytes):
            await ws.send_bytes(message)
        else:
            await ws.send_text(message)
        hub.delivery_ns.add(time.monotonic_ns() - published)
