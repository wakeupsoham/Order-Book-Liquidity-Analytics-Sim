"""Checks against the real exchange. Run with: pytest -n 0 -m live"""

from __future__ import annotations

import asyncio
import ssl
from pathlib import Path

import aiohttp
import certifi
import pytest
from obl_engine import SyncConfig
from obl_ingestion.binance import RequestBudget, RestClient
from obl_ingestion.capture import CaptureConfig, SymbolCapture, _Link
from obl_ingestion.replay import verify_session
from obl_ingestion.session import capture_symbol
from obl_ingestion.settings import Settings

pytestmark = pytest.mark.live


async def test_handover_forced_gap_and_audit(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    captures: list[SymbolCapture] = []
    drop = False
    original = SymbolCapture._on_message

    def lossy(self: SymbolCapture, link: _Link, text: str | bytes) -> None:
        nonlocal drop
        if drop and "depthUpdate" in str(text):
            drop = False
            return
        original(self, link, text)

    monkeypatch.setattr(SymbolCapture, "_on_message", lossy)

    async def until(condition: object) -> None:
        async with asyncio.timeout(30):
            while not condition():  # type: ignore[operator]  # noqa: ASYNC110
                await asyncio.sleep(0.05)

    settings = Settings()
    tls = ssl.create_default_context(cafile=certifi.where())
    sync = SyncConfig()
    sync.refresh_interval = 5_000_000_000
    config = CaptureConfig(settings.ws_url, sync=sync, handover_after_s=8, handover_retry_s=100)
    stop = asyncio.Event()
    async with aiohttp.ClientSession(connector=aiohttp.TCPConnector(ssl=tls)) as http:
        rest = RestClient(http, settings.rest_url, RequestBudget(3000))
        task = asyncio.create_task(
            capture_symbol("BTCUSDT", config, rest, tmp_path, stop, tls, captures=captures)
        )
        try:
            await until(lambda: captures and captures[0].driver.engine.valid)
            sync_state = captures[0].driver.engine
            await until(lambda: captures[0].counts["handovers"] == 1)
            await until(lambda: sync_state.stats()["refreshes_ok"] >= 1)
            assert sync_state.stats()["resyncs"] == 0
            assert captures[0].counts["missed_trades"] == 0

            drop = True
            await until(lambda: sync_state.stats()["sequence_gaps"] == 1)
            await until(lambda: sync_state.valid)
            audited = sync_state.stats()["refreshes_ok"]
            await until(lambda: sync_state.stats()["refreshes_ok"] > audited)
        finally:
            stop.set()
            directory, summary = await task
    assert summary["engine"]["audit_mismatches"] == 0
    assert verify_session(directory).ok
