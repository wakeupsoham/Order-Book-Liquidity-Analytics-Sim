"""The whole capture path against a fake exchange over real sockets.

Two checks run in every scenario:
  - after every input, a LIVE book must equal the exchange's true book;
  - replaying the recording must reproduce the live run at every checkpoint.
"""

from __future__ import annotations

import asyncio
import json
from collections.abc import Awaitable, Callable
from pathlib import Path
from typing import Any

import aiohttp
from aiohttp import web
from fake_exchange import SYMBOL, FakeExchange
from obl_engine import SyncConfig
from obl_ingestion.binance import RequestBudget, RestClient
from obl_ingestion.capture import CaptureConfig, SymbolCapture
from obl_ingestion.driver import EngineDriver
from obl_ingestion.records import Record
from obl_ingestion.replay import ReplayReport, verify_session
from obl_ingestion.session import capture_symbol

MS = 1_000_000


def fast_sync() -> SyncConfig:
    config = SyncConfig()
    config.stale_after = 300 * MS
    config.reconnect_after = 900 * MS
    config.connect_timeout = 1000 * MS
    config.snapshot_timeout = 600 * MS
    config.backoff_base = 50 * MS
    config.backoff_max = 200 * MS
    config.error_retry = 400 * MS
    config.stable_after = 200 * MS
    config.refresh_interval = 60_000 * MS
    return config


class Run:
    """One capture, checked against the truth after every input."""

    def __init__(self, exchange: FakeExchange) -> None:
        self.exchange = exchange
        self.checked = 0
        self.captures: list[SymbolCapture] = []

    @property
    def capture(self) -> SymbolCapture:
        return self.captures[0]

    @property
    def state(self) -> str:
        return self.capture.driver.engine.state if self.captures else ""

    @property
    def stats(self) -> dict[str, int]:
        return self.capture.driver.engine.stats()

    @property
    def path(self) -> list[tuple[str, str]]:
        return [(t["to"], t["reason"]) for t in self.capture.transitions]

    def observe(self, record: Record, driver: EngineDriver) -> None:
        if not driver.engine.valid:
            return
        view = driver.engine.view(10_000)
        assert view is not None
        bids, asks = self.exchange.history[view.last_update_id]
        assert dict(zip(view.bids.prices, view.bids.qtys, strict=True)) == bids
        assert dict(zip(view.asks.prices, view.asks.qtys, strict=True)) == asks
        self.checked += 1

    async def until(self, condition: Callable[[], bool]) -> None:
        async with asyncio.timeout(5):
            while not condition():  # noqa: ASYNC110 - polls state owned by other code
                await asyncio.sleep(0.005)

    async def live_again(self) -> None:
        await self.until(lambda: self.state == "LIVE")


async def scenario(
    exchange: FakeExchange,
    tmp_path: Path,
    script: Callable[[Run], Awaitable[None]],
    **options: Any,
) -> tuple[Run, ReplayReport, dict[str, Any]]:
    run = Run(exchange)
    stop = asyncio.Event()
    config = CaptureConfig(exchange.ws_url, sync=options.pop("sync", fast_sync()), **options)
    async with aiohttp.ClientSession() as http:
        rest = RestClient(http, exchange.rest_url, RequestBudget(1_000_000), timeout_s=0.5)
        task = asyncio.create_task(
            capture_symbol(SYMBOL, config, rest, tmp_path, stop, None, run.observe, run.captures)
        )
        try:
            waiter = asyncio.create_task(run.until(lambda: run.state == "LIVE"))
            await asyncio.wait({task, waiter}, return_when=asyncio.FIRST_COMPLETED)
            await waiter
            await script(run)
            await asyncio.sleep(0.05)
        finally:
            stop.set()
            directory, summary = await task
    assert run.checked > 0
    report = verify_session(directory)
    assert report.ok, report
    assert report.complete
    assert report.final_digest == run.capture.driver.engine.digest()
    assert report.stats == run.stats
    return run, report, summary


async def test_clean_feed(exchange: FakeExchange, tmp_path: Path) -> None:
    async def script(run: Run) -> None:
        await asyncio.sleep(0.5)

    run, report, _ = await scenario(exchange, tmp_path, script)
    assert [state for state, _ in run.path] == ["BUFFERING", "SYNCING", "LIVE"]
    assert run.stats["resyncs"] == 0
    assert report.kinds["trade"] > 20
    assert report.kinds["book_ticker"] > 20


async def test_a_lost_event_is_detected_and_repaired(
    exchange: FakeExchange, tmp_path: Path
) -> None:
    async def script(run: Run) -> None:
        for expected in (1, 2):
            exchange.drop = 1
            await run.until(lambda n=expected: run.stats["sequence_gaps"] == n)
            await run.live_again()
            await asyncio.sleep(0.3)  # let the failure count clear

    run, _, _ = await scenario(exchange, tmp_path, script)
    assert ("RESYNCING", "SEQUENCE_GAP") in run.path
    assert exchange.connections == 1  # the healthy socket was kept


async def test_duplicates_are_harmless(exchange: FakeExchange, tmp_path: Path) -> None:
    async def script(run: Run) -> None:
        before = run.stats["events_ignored_old"]
        exchange.duplicate = 20
        await run.until(lambda: run.stats["events_ignored_old"] >= before + 20)

    run, _, _ = await scenario(exchange, tmp_path, script)
    assert run.stats["resyncs"] == 0


async def test_out_of_order_events_resync(exchange: FakeExchange, tmp_path: Path) -> None:
    async def script(run: Run) -> None:
        exchange.swap = 1
        await run.until(lambda: run.stats["sequence_gaps"] == 1)
        await run.live_again()

    await scenario(exchange, tmp_path, script)


async def test_malformed_messages(exchange: FakeExchange, tmp_path: Path) -> None:
    async def script(run: Run) -> None:
        bad_trade = {"stream": "testusdt@aggTrade", "data": {"a": "x"}}
        await exchange.send_raw(json.dumps(bad_trade))
        await run.until(lambda: run.capture.counts["rejected"] == 1)
        assert run.state == "LIVE"  # a bad trade says nothing about the book

        await exchange.send_raw('{"stream": "testusdt@depth@100ms", "data": {"U": ')
        await run.until(lambda: run.stats["events_rejected"] == 1)
        await run.live_again()

    run, report, _ = await scenario(exchange, tmp_path, script)
    assert ("RESYNCING", "INVALID_EVENT") in run.path
    assert report.kinds["rejected"] == 1


async def test_disconnect_reconnects(exchange: FakeExchange, tmp_path: Path) -> None:
    async def script(run: Run) -> None:
        exchange.refuse_connections = 2  # long enough for trades to be missed
        await exchange.disconnect_all()
        await run.until(lambda: run.state != "LIVE")
        await run.live_again()

    run, _, summary = await scenario(exchange, tmp_path, script)
    assert ("RESYNCING", "CONNECTION_LOST") in run.path
    assert exchange.connections == 2
    assert summary["missed_trades"] > 0  # the outage is reported, not hidden


async def test_refused_connections_back_off_through_error(
    exchange: FakeExchange, tmp_path: Path
) -> None:
    async def script(run: Run) -> None:
        exchange.refuse_connections = 4
        await exchange.disconnect_all()
        await run.until(lambda: run.state == "ERROR")
        await run.live_again()

    sync = fast_sync()
    sync.max_failures = 4
    await scenario(exchange, tmp_path, script, sync=sync)


async def test_silence_is_stale_then_recovers(exchange: FakeExchange, tmp_path: Path) -> None:
    async def script(run: Run) -> None:
        exchange.stalled = True
        await run.until(lambda: run.state == "STALE")
        assert not run.capture.driver.engine.valid
        exchange.stalled = False  # events were lost meanwhile, so this is a gap
        await run.live_again()

    run, _, _ = await scenario(exchange, tmp_path, script)
    assert ("STALE", "DATA_TIMEOUT") in run.path


async def test_long_silence_forces_a_new_connection(exchange: FakeExchange, tmp_path: Path) -> None:
    async def script(run: Run) -> None:
        exchange.stalled = True
        await run.until(lambda: run.state == "CONNECTING" or exchange.connections == 2)
        exchange.stalled = False
        await run.live_again()

    await scenario(exchange, tmp_path, script)
    assert exchange.connections == 2


async def test_snapshot_errors_are_retried(exchange: FakeExchange, tmp_path: Path) -> None:
    async def script(run: Run) -> None:
        exchange.snapshot_responses.extend(
            [web.Response(status=500), web.Response(text="<html>"), web.Response(text="{}")]
        )
        exchange.drop = 1
        await run.until(lambda: run.capture.counts["snapshots_failed"] == 3)
        await run.live_again()

    await scenario(exchange, tmp_path, script)


async def test_rate_limiting_stops_requests(exchange: FakeExchange, tmp_path: Path) -> None:
    async def script(run: Run) -> None:
        exchange.snapshot_responses.append(web.Response(status=429, headers={"Retry-After": "1"}))
        served = exchange.snapshots_served
        exchange.drop = 1
        await run.until(lambda: run.capture.counts["snapshots_failed"] >= 2)
        # Later attempts fail locally instead of reaching the exchange.
        assert exchange.snapshots_served == served
        assert not exchange.snapshot_responses
        await run.live_again()

    sync = fast_sync()
    sync.max_failures = 50
    await scenario(exchange, tmp_path, script, sync=sync)


async def test_slow_snapshots_still_bridge(exchange: FakeExchange, tmp_path: Path) -> None:
    async def script(run: Run) -> None:
        exchange.snapshot_delay_s = 0.3  # taken early, delivered late
        exchange.drop = 1
        await run.until(lambda: run.stats["sequence_gaps"] == 1)
        await run.live_again()

    await scenario(exchange, tmp_path, script)


async def test_refresh_audits_pass_and_catch_a_wrong_book(
    exchange: FakeExchange, tmp_path: Path
) -> None:
    async def script(run: Run) -> None:
        await run.until(lambda: run.stats["refreshes_ok"] >= 2)
        assert run.stats["resyncs"] == 0
        exchange.corrupt_snapshots = 1
        await run.until(lambda: run.stats["audit_mismatches"] == 1)
        await run.live_again()

    sync = fast_sync()
    sync.refresh_interval = 200 * MS
    await scenario(exchange, tmp_path, script, sync=sync)


async def test_planned_handover_never_leaves_live(exchange: FakeExchange, tmp_path: Path) -> None:
    async def script(run: Run) -> None:
        await run.until(lambda: run.capture.counts["handovers"] >= 2)

    run, report, summary = await scenario(
        exchange, tmp_path, script, handover_after_s=0.4, handover_retry_s=0.1
    )
    assert run.stats["resyncs"] == 0
    assert [state for state, _ in run.path] == ["BUFFERING", "SYNCING", "LIVE"]
    assert summary["missed_trades"] == 0
    assert report.kinds["handover"] >= 2


async def test_handover_waits_for_a_lagging_connection_to_catch_up(
    exchange: FakeExchange, tmp_path: Path
) -> None:
    async def script(run: Run) -> None:
        exchange.lag_first_client = 20  # the new connection starts well ahead
        await asyncio.sleep(0.2)
        await exchange.send_raw(json.dumps({"stream": "!serverShutdown", "data": {"T": 1}}))
        await run.until(lambda: run.capture.counts["handovers"] == 1)
        exchange.lag_first_client = 0

    run, report, summary = await scenario(exchange, tmp_path, script)
    assert run.stats["resyncs"] == 0
    assert summary["missed_trades"] == 0
    # The fake sends one trade and one quote per batch, so none may be missing.
    assert abs(report.kinds["trade"] - report.kinds["book_ticker"]) <= 1


async def test_server_shutdown_notice_triggers_handover(
    exchange: FakeExchange, tmp_path: Path
) -> None:
    async def script(run: Run) -> None:
        await exchange.send_raw(json.dumps({"stream": "!serverShutdown", "data": {"T": 1}}))
        await run.until(lambda: run.capture.counts["handovers"] == 1)

    run, _, _ = await scenario(exchange, tmp_path, script)
    assert run.stats["resyncs"] == 0


async def test_a_failed_handover_does_not_disturb_the_book(
    exchange: FakeExchange, tmp_path: Path
) -> None:
    async def script(run: Run) -> None:
        exchange.refuse_connections = 1
        await exchange.send_raw(json.dumps({"stream": "!serverShutdown", "data": {"T": 1}}))
        await run.until(lambda: run.capture.counts["handovers"] == 1)

    run, _, summary = await scenario(exchange, tmp_path, script, handover_retry_s=0.2)
    assert run.stats["resyncs"] == 0
    assert summary["connections"] == 3
