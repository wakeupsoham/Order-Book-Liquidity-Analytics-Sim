"""Starting, stopping and failing."""

from __future__ import annotations

import asyncio
import json
import os
import signal
import socket
import sys
import time
from pathlib import Path

import aiohttp
import pytest
from conftest import running
from fake_exchange import SYMBOL, FakeExchange
from obl_ingestion.replay import verify_session
from obl_ingestion.settings import Settings
from test_streams import silent_client


async def test_shutdown_closes_clients_and_finishes_the_recording(settings: Settings) -> None:
    async with running(settings) as api:
        sock = await silent_client(api, "trades")
        for _ in range(100):
            api.server.market.hub.publish("trades", SYMBOL, "x" * 50_000)
            await asyncio.sleep(0)
        async with api.ws("orderbook") as ws:
            directory = settings.data_dir / api.feed.session_id
            started = time.monotonic()
            stopping = asyncio.create_task(api.stop())
            while (message := await ws.receive(timeout=5)).type is aiohttp.WSMsgType.TEXT:
                pass
            assert message.type is aiohttp.WSMsgType.CLOSE and ws.close_code == 1012
        await stopping
        assert time.monotonic() - started < 4
        sock.close()
    assert json.loads((directory / "session.json").read_text())["status"] == "complete"
    report = verify_session(directory)
    assert report.ok and report.complete


async def test_if_the_capture_dies_the_server_stops(
    settings: Settings, monkeypatch: pytest.MonkeyPatch
) -> None:
    async with running(settings) as api:

        def broken(*_: object) -> None:
            raise RuntimeError("boom")

        api.feed.capture.on_applied = broken
        async with asyncio.timeout(5):
            await api.task
        assert "boom" in repr(api.server.failure)


async def obl_serve(env: dict[str, str]) -> asyncio.subprocess.Process:
    return await asyncio.create_subprocess_exec(
        sys.executable, "-m", "obl_ingestion.cli", "serve",
        env={**os.environ, **env},
        stdout=asyncio.subprocess.PIPE,
        stderr=asyncio.subprocess.PIPE,
    )  # fmt: skip


def environment(exchange: FakeExchange, data: Path, port: int) -> dict[str, str]:
    return {
        "OBL_SYMBOLS": SYMBOL,
        "OBL_WS_URL": exchange.ws_url,
        "OBL_REST_URL": exchange.rest_url,
        "OBL_DATA_DIR": str(data),
        "OBL_API_PORT": str(port),
    }


def free_port() -> int:
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        return sock.getsockname()[1]


@pytest.mark.parametrize(("sig", "code"), [(signal.SIGINT, 0), (signal.SIGTERM, -signal.SIGTERM)])
async def test_signals_stop_the_command_cleanly(
    exchange: FakeExchange, tmp_path: Path, sig: signal.Signals, code: int
) -> None:
    port = free_port()
    process = await obl_serve(environment(exchange, tmp_path, port))
    async with aiohttp.ClientSession() as http, asyncio.timeout(20):
        while True:
            try:
                async with http.get(f"http://127.0.0.1:{port}/api/health") as response:
                    if response.status == 200:
                        break
            except aiohttp.ClientConnectionError:
                assert process.returncode is None
            await asyncio.sleep(0.05)
        process.send_signal(sig)
        _, err = await process.communicate()
    assert process.returncode == code, err.decode()
    assert all(json.loads(line) for line in err.decode().splitlines())  # every line is JSON
    (directory,) = os.scandir(tmp_path)
    assert verify_session(Path(directory.path)).complete


async def test_an_unknown_symbol_fails_at_once(exchange: FakeExchange, tmp_path: Path) -> None:
    env = environment(exchange, tmp_path, 0) | {"OBL_SYMBOLS": "NOSUCH"}
    process = await obl_serve(env)
    async with asyncio.timeout(15):
        _, err = await process.communicate()
    assert process.returncode == 1
    assert "obl: could not start: " in err.decode()


async def test_a_taken_port_leaves_no_recording(exchange: FakeExchange, tmp_path: Path) -> None:
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        sock.listen()
        env = environment(exchange, tmp_path, sock.getsockname()[1])
        process = await obl_serve(env)
        async with asyncio.timeout(15):
            await process.communicate()
    assert process.returncode != 0
    assert not os.listdir(tmp_path)
