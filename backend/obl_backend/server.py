"""Runs the capture and the web server in one process and one event loop."""

from __future__ import annotations

import asyncio
import contextlib
import logging
import sys
from collections.abc import AsyncIterator

import uvicorn
from fastapi import FastAPI
from obl_ingestion import logs
from obl_ingestion.binance import RestError
from obl_ingestion.capture import SymbolCapture
from obl_ingestion.replay import heatmap_config
from obl_ingestion.session import Observer, run
from obl_ingestion.settings import Settings
from uvicorn.protocols.websockets.websockets_sansio_impl import WebSocketsSansIOProtocol

from .app import Market, create_app
from .feed import SymbolFeed

log = logging.getLogger("obl.server")

_PING_S = 10.0
_ABORT_AFTER_S = 1.0
_SHUTDOWN_S = 5.0


class StreamProtocol(WebSocketsSansIOProtocol):
    """Drops clients that stop reading.

    Uvicorn closes a connection whose pings go unanswered, but closing waits for
    unsent data. If the client never reads, that wait never ends, so give up on it.
    """

    def keepalive_timeout(self) -> None:
        super().keepalive_timeout()
        self.loop.call_later(_ABORT_AFTER_S, self.transport.abort)

    def shutdown(self) -> None:
        super().shutdown()
        self.loop.call_later(_ABORT_AFTER_S, self.transport.abort)


class Server:
    """The web server, with the capture as part of its lifetime.

    Requests are accepted only once every symbol is being captured. If the capture
    fails later, the server stops: a live-looking API over a dead feed is worse
    than none.
    """

    def __init__(self, settings: Settings) -> None:
        self.settings = settings
        self.market = Market(settings)
        self.failure: BaseException | None = None
        self._started = asyncio.Event()  # every symbol is running, or the attempt failed
        config = uvicorn.Config(
            create_app(self.market, self._lifespan),
            host=settings.api_host,
            port=settings.api_port,
            ws=StreamProtocol,
            ws_ping_interval=_PING_S,
            ws_ping_timeout=_PING_S,
            ws_max_size=1024,  # clients have nothing to say
            ws_per_message_deflate=False,
            timeout_graceful_shutdown=int(_SHUTDOWN_S),
            access_log=False,
            log_config=None,  # ours is already set up
        )
        self.uvicorn = uvicorn.Server(config)

    def _on_start(self, capture: SymbolCapture, session_id: str) -> Observer:
        feed = SymbolFeed(capture, session_id, self.market.hub, self.settings)
        self.market.feeds[feed.symbol] = feed
        if len(self.market.feeds) == len(self.settings.symbols):
            self._started.set()
        return feed.observe

    async def _capture(self, stop: asyncio.Event) -> None:
        try:
            heatmap = heatmap_config(self.settings.heatmap)
            await run(self.settings, stop, on_start=self._on_start, heatmap=heatmap)
        except Exception as exc:  # reported by serve(), which also sets the exit code
            self.failure = exc
            log.error("capture failed; stopping", extra={"error": repr(exc)}, exc_info=exc)
        finally:
            self._started.set()
            self.uvicorn.should_exit = True

    @contextlib.asynccontextmanager
    async def _lifespan(self, _: FastAPI) -> AsyncIterator[None]:
        stop = asyncio.Event()
        capture = asyncio.create_task(self._capture(stop))
        try:
            await self._started.wait()
            if self.failure is not None:
                raise RuntimeError("the capture could not start")
            yield
        finally:
            stop.set()
            await capture  # finishes the recordings


def serve(settings: Settings) -> int:
    logs.configure(settings.log_level)
    server = Server(settings)
    # Claim the port first: failing later would leave an empty recording behind.
    listener = server.uvicorn.config.bind_socket()
    try:
        server.uvicorn.run(sockets=[listener])
    except KeyboardInterrupt:
        pass  # Ctrl-C, re-raised by uvicorn after a clean shutdown
    except SystemExit:
        if server.failure is None:
            raise
    if server.failure is None:
        return 0
    if isinstance(server.failure, ExceptionGroup):
        refused, _ = server.failure.split(RestError)
        for exc in refused.exceptions if refused else ():
            print(f"obl: could not start: {exc}", file=sys.stderr)
    return 1
