"""Runs captures and owns their session directories."""

from __future__ import annotations

import asyncio
import logging
import secrets
import ssl
import time
from collections.abc import Callable
from datetime import UTC, datetime
from pathlib import Path
from typing import Any

import aiohttp
import certifi
from obl_engine import ANALYTICS_VERSION, HeatmapConfig, SyncConfig

from .binance import RequestBudget, RestClient, RestError
from .capture import CaptureConfig, SymbolCapture
from .driver import EngineDriver
from .journal import JournalWriter, write_json_atomic
from .records import SCHEMA_VERSION, Record
from .replay import analytics_config, config_to_dict
from .settings import Settings

log = logging.getLogger("obl.session")

Observer = Callable[[Record, EngineDriver], None]
OnStart = Callable[[SymbolCapture, str], Observer]
"""Given a capture that is about to run and its session ID, returns its observer."""


def _now() -> str:
    return datetime.now(UTC).isoformat(timespec="milliseconds")


async def capture_symbol(
    symbol: str,
    config: CaptureConfig,
    rest: RestClient,
    data_dir: Path,
    stop: asyncio.Event,
    tls: ssl.SSLContext | None,
    observer: Observer | None = None,
    captures: list[SymbolCapture] | None = None,
    on_start: OnStart | None = None,
) -> tuple[Path, dict[str, Any]]:
    """Capture one symbol until `stop` is set. Returns its directory and summary."""
    instrument = await rest.instrument(symbol)
    session_id = (
        f"{datetime.now(UTC):%Y%m%dT%H%M%SZ}-{instrument.venue}-{symbol}-{secrets.token_hex(3)}"
    )
    directory = data_dir / session_id
    directory.mkdir(parents=True)
    meta: dict[str, Any] = {
        "schema_version": SCHEMA_VERSION,
        "session_id": session_id,
        "status": "recording",
        "venue": instrument.venue,
        "symbol": symbol,
        "price_decimals": instrument.price_decimals,
        "qty_decimals": instrument.qty_decimals,
        "sync_config": config_to_dict(config.sync),
        "analytics_version": ANALYTICS_VERSION,
        "analytics_config": config_to_dict(config.analytics),
        "started_at": _now(),
        "ended_at": None,
        "clock_offset": await _clock_offset(rest),
    }
    path = directory / "session.json"
    write_json_atomic(path, meta)

    journal = JournalWriter(directory)
    capture = SymbolCapture(instrument, config, rest, journal, tls, observer)
    if captures is not None:
        captures.append(capture)
    clean = False
    try:
        if on_start is not None:
            capture.on_applied = on_start(capture, session_id)
        await capture.run(stop)
        clean = True
    finally:
        await asyncio.to_thread(journal.close)
        summary = capture.status()
        complete = clean and journal.failure is None
        meta |= {
            "status": "complete" if complete else "incomplete",
            "ended_at": _now(),
            "summary": summary,
            "transitions": list(capture.transitions),
        }
        write_json_atomic(path, meta)
        log.info("session closed", extra={"session_id": session_id, "status": meta["status"]})
    return directory, summary


async def _clock_offset(rest: RestClient) -> dict[str, int] | None:
    try:
        offset = await rest.clock_offset()
    except RestError as exc:
        log.warning("clock offset unavailable", extra={"error": str(exc)})
        return None
    return {"offset_us": offset.offset_us, "uncertainty_us": offset.uncertainty_us}


async def run(
    settings: Settings,
    stop: asyncio.Event,
    duration_s: float | None = None,
    on_start: OnStart | None = None,
    heatmap: HeatmapConfig | None = None,
) -> list[tuple[Path, dict[str, Any]]]:
    """Capture every configured symbol until stopped, or for `duration_s`.

    With `heatmap`, observers must collect the heat map columns."""
    # An explicit CA bundle: some Python builds ship without one.
    tls = ssl.create_default_context(cafile=certifi.where())
    sync = SyncConfig()
    sync.refresh_interval = int(settings.refresh_interval_s * 1e9)
    sync.stale_after = int(settings.stale_after_s * 1e9)
    config = CaptureConfig(
        settings.ws_url,
        snapshot_limit=settings.snapshot_limit,
        sync=sync,
        analytics=analytics_config(settings.analytics),
        heatmap=heatmap,
    )

    async with aiohttp.ClientSession(connector=aiohttp.TCPConnector(ssl=tls)) as http:
        rest = RestClient(http, settings.rest_url, RequestBudget(settings.rest_weight_per_minute))
        captures: list[SymbolCapture] = []
        ws_tls = tls if settings.ws_url.startswith("wss://") else None
        async with asyncio.TaskGroup() as group:
            tasks = [
                group.create_task(
                    capture_symbol(
                        s,
                        config,
                        rest,
                        settings.data_dir,
                        stop,
                        ws_tls,
                        captures=captures,
                        on_start=on_start,
                    )
                )
                for s in settings.symbols
            ]
            reporter = group.create_task(_report(captures))
            timer = group.create_task(_stop_after(stop, duration_s))
            results = [await t for t in tasks]
            reporter.cancel()
            timer.cancel()
        return results


async def _stop_after(stop: asyncio.Event, duration_s: float | None) -> None:
    if duration_s is not None:
        await asyncio.sleep(duration_s)
        stop.set()


async def _report(captures: list[SymbolCapture]) -> None:
    while True:
        await asyncio.sleep(30.0 - time.monotonic() % 30.0)
        for capture in captures:
            log.info("status", extra=capture.status())
