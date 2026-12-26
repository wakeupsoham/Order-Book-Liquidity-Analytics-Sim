from __future__ import annotations

import asyncio
import json
from collections.abc import AsyncIterator, Awaitable, Callable
from contextlib import asynccontextmanager
from pathlib import Path
from typing import Any

import aiohttp
import pytest
import pytest_asyncio
from fake_exchange import SYMBOL, FakeExchange
from obl_backend.feed import SymbolFeed
from obl_backend.server import Server
from obl_ingestion.settings import Settings


@pytest_asyncio.fixture
async def exchange() -> AsyncIterator[FakeExchange]:
    fake = FakeExchange()
    await fake.start()
    yield fake
    await fake.stop()


class Client:
    """Talks to a running server over real sockets."""

    def __init__(self, server: Server, task: asyncio.Task[None], http: aiohttp.ClientSession):
        self.server = server
        self.task = task
        self.http = http
        self.port: int = server.uvicorn.servers[0].sockets[0].getsockname()[1]
        self.url = f"http://127.0.0.1:{self.port}"

    @property
    def feed(self) -> SymbolFeed:
        return self.server.market.feeds[SYMBOL]

    async def get(self, path: str, status: int = 200) -> Any:
        async with self.http.get(self.url + path) as response:
            body = await response.read()
            assert response.status == status, body
            return json.loads(body) if response.content_type == "application/json" else body

    def ws(self, channel: str, query: str = "", **options: Any) -> Any:
        return self.http.ws_connect(f"{self.url}/ws/{channel}{query}", **options)

    async def until(self, condition: Callable[[], bool], timeout_s: float = 5) -> None:
        async with asyncio.timeout(timeout_s):
            while not condition():  # noqa: ASYNC110 - polls state owned by other code
                await asyncio.sleep(0.01)

    async def stop(self) -> None:
        self.server.uvicorn.should_exit = True
        await self.task


Start = Callable[..., Awaitable[Client]]


@asynccontextmanager
async def running(settings: Settings) -> AsyncIterator[Client]:
    server = Server(settings)
    task = asyncio.create_task(server.uvicorn.serve())
    async with aiohttp.ClientSession() as http:
        async with asyncio.timeout(5):
            while not server.uvicorn.started:
                assert not task.done(), task
                await asyncio.sleep(0.01)
        client = Client(server, task, http)
        try:
            await client.until(lambda: client.feed.status()["valid"])
            yield client
        finally:
            await client.stop()


@pytest.fixture
def settings(exchange: FakeExchange, tmp_path: Path) -> Settings:
    return Settings(
        symbols=[SYMBOL],
        ws_url=exchange.ws_url,
        rest_url=exchange.rest_url,
        data_dir=tmp_path / "data",
        stale_after_s=0.5,
        api_port=0,
        ui_dir=tmp_path / "none",
    )
