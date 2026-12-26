"""Live capture of one symbol.

Every input, whether a message, a timer tick or a lost connection, takes the same
path: number it, record it, apply it to the engine, carry out what the engine
asks for. All of it runs on the event loop, so the recorded order is exactly the
order the engine saw.

The engine owns every decision about retries, timeouts and resynchronization.
This module only performs them, with one exception: planned handovers between
two healthy connections, which the engine never needs to know about.
"""

from __future__ import annotations

import asyncio
import logging
import ssl
import time
from collections import Counter, deque
from collections.abc import Callable, Coroutine, Mapping
from dataclasses import dataclass, field, replace
from typing import TYPE_CHECKING, Any

from obl_engine import AnalyticsConfig, ConnectAction, HeatmapConfig, SnapshotAction, SyncConfig
from websockets.asyncio.client import connect
from websockets.exceptions import WebSocketException

from .binance import Normalizer, RestClient, RestError, ServerShutdown, stream_path
from .driver import EngineDriver
from .instrument import Instrument
from .journal import JournalWriter
from .metrics import LatencyWindow
from .records import Kind, Record

if TYPE_CHECKING:
    from obl_engine import LiquidityEvent

log = logging.getLogger("obl.capture")

MAX_MESSAGE_BYTES = 4 * 1024 * 1024
_TICK_S = 0.1
_CHECKPOINT_S = 10.0


@dataclass(slots=True, frozen=True)
class CaptureConfig:
    ws_url: str
    snapshot_limit: int = 5000
    sync: SyncConfig = field(default_factory=SyncConfig)
    analytics: AnalyticsConfig = field(default_factory=AnalyticsConfig)
    heatmap: HeatmapConfig | None = None
    """If set, the observer must collect the engine's heat map columns."""
    handover_after_s: float = 23 * 3600.0
    """Replace connections before Binance's 24 h limit closes them."""
    handover_timeout_s: float = 30.0
    handover_retry_s: float = 60.0
    handover_quiet_s: float = 3.0
    """How long to overlap before accepting that a stream is merely quiet."""


class _Link:
    """One physical WebSocket connection."""

    def __init__(self, conn_id: int) -> None:
        self.conn_id = conn_id
        self.task: asyncio.Task[None] | None = None
        self.started_at = time.monotonic()
        self.open = False
        # Used only while this link is a successor waiting to take over.
        self.held: deque[Record] = deque()
        self.first_ids: dict[Kind, int] = {}

    def hold(self, r: Record) -> None:
        self.held.append(r)
        first = {Kind.DEPTH: r.first_id, Kind.TRADE: r.trade_id, Kind.BOOK_TICKER: r.last_id}
        if (value := first.get(r.kind)) is not None:
            self.first_ids.setdefault(r.kind, value)


def streams_joined(
    first_ids: Mapping[Kind, int],
    *,
    last_depth_id: int | None,
    last_trade_id: int | None,
    last_quote_id: int,
    quiet: bool,
) -> bool:
    """Whether switching connections now would lose nothing.

    `first_ids` is where the new connection starts in each stream; the others are
    where the old one has got to. `quiet` means they have overlapped for long
    enough that a stream with no messages simply has none.
    """
    depth = first_ids.get(Kind.DEPTH)
    if depth is None or last_depth_id is None or depth > last_depth_id + 1:
        return False
    trade = first_ids.get(Kind.TRADE)
    if trade is None or last_trade_id is None:
        if not quiet:
            return False
    elif trade > last_trade_id + 1:
        return False
    # Quote IDs are not consecutive, so the old connection must reach the same one.
    quote = first_ids.get(Kind.BOOK_TICKER)
    return quiet if quote is None else quote <= last_quote_id


class SymbolCapture:
    def __init__(
        self,
        instrument: Instrument,
        config: CaptureConfig,
        rest: RestClient,
        journal: JournalWriter,
        tls: ssl.SSLContext | None,
        on_applied: Callable[[Record, EngineDriver], None] | None = None,
    ) -> None:
        self.instrument = instrument
        self.driver = EngineDriver(config.sync, config.analytics, config.heatmap)
        self._config = config
        self._rest = rest
        self._journal = journal
        self._tls = tls
        self.on_applied = on_applied
        self._normalizer = Normalizer(instrument)
        self._url = config.ws_url.rstrip("/") + stream_path(instrument.symbol)

        self._seq = 0
        self._primary: _Link | None = None
        self._successor: _Link | None = None
        self._handover_due = False
        self._next_handover_at = 0.0
        self._tasks: set[asyncio.Task[None]] = set()
        self._last_depth_id: int | None = None
        self._last_quote_id = -1
        self._last_trade_id: int | None = None
        self._recording_failure_logged = False
        self._crash: BaseException | None = None

        self.counts: dict[str, int] = {
            "messages": 0,
            "rejected": 0,
            "duplicates_dropped": 0,
            "missed_trades": 0,
            "connections": 0,
            "handovers": 0,
            "snapshots_failed": 0,
        }
        self.handling_ns = LatencyWindow()
        self.exchange_lag_us = LatencyWindow()
        self.loop_delay_ns = LatencyWindow()
        self.live_ticks = 0
        self.ticks = 0
        self.transitions: deque[dict[str, Any]] = deque(maxlen=1000)
        self.events: deque[LiquidityEvent] = deque(maxlen=1000)
        """Recent liquidity events. Not recorded: replay reproduces them."""
        self.new_events: list[LiquidityEvent] = []
        """Events found since the previous tick; set before a tick's observer runs."""
        self.event_counts: Counter[str] = Counter()

    # --- Lifecycle ---------------------------------------------------------

    async def run(self, stop: asyncio.Event) -> None:
        self._note(Kind.START)
        next_tick = time.monotonic()
        next_checkpoint = next_tick + _CHECKPOINT_S
        try:
            while not stop.is_set():
                if self._crash is not None:
                    raise self._crash
                next_tick += _TICK_S
                delay = next_tick - time.monotonic()
                await asyncio.sleep(max(0.0, delay))
                now = time.monotonic()
                self.loop_delay_ns.add(max(0, int((now - next_tick) * 1e9)))
                if now - next_tick > 1.0:
                    next_tick = now  # after a long stall, do not fire a burst of ticks
                self._note(Kind.TICK)
                self.ticks += 1
                self.live_ticks += self.driver.engine.valid
                self._manage_handover(now)
                if now >= next_checkpoint:
                    next_checkpoint = now + _CHECKPOINT_S
                    self._checkpoint()
                    self._log_recording_failure()
        finally:
            await self._shut_down()

    async def _shut_down(self) -> None:
        links = [link for link in (self._primary, self._successor) if link]
        self._primary = self._successor = None  # their last events are not inputs
        pending = [link.task for link in links if link.task] + list(self._tasks)
        for task in pending:
            task.cancel()
        await asyncio.gather(*pending, return_exceptions=True)
        self._collect_events()
        self._checkpoint()

    @property
    def recording(self) -> bool:
        return self._journal.failure is None

    def status(self) -> dict[str, Any]:
        view = self.driver.engine.view(1)
        return {
            "symbol": self.instrument.symbol,
            "state": self.driver.engine.state,
            "valid": self.driver.engine.valid,
            "last_update_id": view.last_update_id if view else None,
            "coverage_bps": view.coverage_bps if view else None,
            "live_fraction": round(self.live_ticks / self.ticks, 4) if self.ticks else 0.0,
            "records": self._seq,
            "recording_failure": self._journal.failure,
            "journal_max_queue": self._journal.max_depth,
            **self.counts,
            "engine": self.driver.engine.stats(),
            "events": dict(sorted(self.event_counts.items())),
            "handling_us": self.handling_ns.summary(1_000),
            "exchange_lag_ms": self.exchange_lag_us.summary(1_000),
            "loop_delay_ms": self.loop_delay_ns.summary(1_000_000),
        }

    # --- The single input path ---------------------------------------------

    def _apply(self, record: Record) -> None:
        record = replace(record, seq=self._seq)
        self._seq += 1
        self._journal.append(record)
        step = self.driver.apply(record)
        if step is not None:
            for t in step.transitions:
                self.transitions.append(
                    {"seq": record.seq, "from": t.from_state, "to": t.to_state, "reason": t.reason}
                )
                log.info(
                    "sync state changed",
                    extra={
                        "symbol": self.instrument.symbol,
                        "from_state": t.from_state,
                        "to_state": t.to_state,
                        "reason": t.reason,
                    },
                )
            for action in step.actions:
                self._perform(action)
        if record.kind is Kind.TICK:
            self._collect_events()
        if self.on_applied is not None:
            self.on_applied(record, self.driver)

    def _note(self, kind: Kind, **values: Any) -> None:
        self._apply(
            Record(
                kind=kind,
                recv_wall_us=time.time_ns() // 1000,
                recv_mono_ns=time.monotonic_ns(),
                **values,
            )
        )

    def _collect_events(self) -> None:
        self.new_events = found = self.driver.engine.take_events()
        self.events.extend(found)
        self.event_counts.update(e["type"] for e in found)

    def _checkpoint(self) -> None:
        engine = self.driver.engine
        view = engine.view(0)
        self._note(
            Kind.CHECKPOINT,
            state=engine.state,
            digest=engine.digest(),
            analytics_digest=engine.analytics_digest(),
            last_id=view.last_update_id if view else None,
        )

    def _perform(self, action: ConnectAction | SnapshotAction) -> None:
        if isinstance(action, ConnectAction):
            self._open_primary(action.conn_id)
        else:
            self._spawn(self._fetch_snapshot(action.request_id))

    def _spawn(self, work: Coroutine[Any, Any, None]) -> asyncio.Task[None]:
        task = asyncio.create_task(work)
        self._tasks.add(task)  # keeps it alive even once its link is discarded
        task.add_done_callback(self._on_task_done)
        return task

    def _on_task_done(self, task: asyncio.Task[None]) -> None:
        self._tasks.discard(task)
        if not task.cancelled() and (exc := task.exception()) is not None:
            self._crash = exc  # a bug, not a network error: run() raises it

    # --- Snapshots ---------------------------------------------------------

    async def _fetch_snapshot(self, request_id: int) -> None:
        limit = self._config.snapshot_limit
        try:
            body = await self._rest.depth(self.instrument.symbol, limit)
            wall_us, mono_ns = time.time_ns() // 1000, time.monotonic_ns()
            record = self._normalizer.snapshot(body, limit, request_id, wall_us, mono_ns)
        except (RestError, ValueError) as exc:
            self.counts["snapshots_failed"] += 1
            log.warning(
                "snapshot failed", extra={"symbol": self.instrument.symbol, "error": str(exc)[:300]}
            )
            self._note(Kind.SNAPSHOT_FAILED, request_id=request_id, detail=str(exc)[:300])
            return
        self._apply(record)

    # --- Connections -------------------------------------------------------

    def _open_primary(self, conn_id: int) -> None:
        for link in (self._primary, self._successor):
            self._discard(link)
        self._successor = None
        self._handover_due = False
        self._last_depth_id = None
        self._last_quote_id = -1  # IDs could restart; only compare within a connection
        self._primary = self._start_link(conn_id)

    def _start_link(self, conn_id: int) -> _Link:
        link = _Link(conn_id)
        self.counts["connections"] += 1
        link.task = self._spawn(self._run_link(link))
        return link

    @staticmethod
    def _discard(link: _Link | None) -> None:
        if link is not None and link.task is not None:
            link.task.cancel()

    async def _run_link(self, link: _Link) -> None:
        reason = "closed by the exchange"
        try:
            async with connect(
                self._url,
                ssl=self._tls,
                max_size=MAX_MESSAGE_BYTES,
                compression=None,
                close_timeout=2,
                # Binance pings us and the library answers. Silence is judged by
                # the engine's staleness rules, so no second timer is needed.
                ping_interval=None,
            ) as ws:
                link.open = True
                if link is self._primary:
                    self._note(Kind.CONNECTED, conn_id=link.conn_id)
                async for text in ws:
                    self._on_message(link, text)
        except (OSError, WebSocketException, TimeoutError) as exc:
            reason = f"{type(exc).__name__}: {exc}"[:300]
        link.open = False
        self._on_link_lost(link, reason)

    def _on_link_lost(self, link: _Link, reason: str) -> None:
        if link is self._successor:
            self._abandon_handover(reason)
        elif link is self._primary:
            log.warning(
                "connection lost", extra={"symbol": self.instrument.symbol, "error": reason}
            )
            self._note(Kind.DISCONNECTED, conn_id=link.conn_id, detail=reason)

    # --- Messages ----------------------------------------------------------

    def _on_message(self, link: _Link, text: str | bytes) -> None:
        wall_us, mono_ns = time.time_ns() // 1000, time.monotonic_ns()
        if link is not self._primary and link is not self._successor:
            return  # already replaced
        self.counts["messages"] += 1
        parsed = self._normalizer.message(text, wall_us, mono_ns, link.conn_id)
        if isinstance(parsed, ServerShutdown):
            if link is self._primary:
                log.info("server shutdown announced", extra={"symbol": self.instrument.symbol})
                self._handover_due = True
            return
        if link is self._successor:
            if parsed.kind is Kind.DEPTH_REJECTED:
                self._abandon_handover("invalid message")
                return
            link.hold(parsed)
        else:
            self._feed(parsed)
        if self._successor is not None:
            self._try_promote()
        self.handling_ns.add(time.monotonic_ns() - mono_ns)

    def _feed(self, r: Record) -> None:
        """Apply a market message, dropping repeats of trades and quotes."""
        match r.kind:
            case Kind.TRADE:
                assert r.trade_id is not None
                if self._last_trade_id is not None:
                    if r.trade_id <= self._last_trade_id:
                        self.counts["duplicates_dropped"] += 1
                        return
                    self.counts["missed_trades"] += r.trade_id - self._last_trade_id - 1
                self._last_trade_id = r.trade_id
            case Kind.BOOK_TICKER:
                assert r.last_id is not None
                if r.last_id <= self._last_quote_id:
                    self.counts["duplicates_dropped"] += 1
                    return
                self._last_quote_id = r.last_id
            case Kind.DEPTH:
                # Repeated depth is passed on: the engine is the judge of continuity.
                assert r.last_id is not None and r.exchange_ts_us is not None
                self._last_depth_id = max(self._last_depth_id or 0, r.last_id)
                self.exchange_lag_us.add(r.recv_wall_us - r.exchange_ts_us)
            case _:
                self.counts["rejected"] += 1
                log.warning(
                    "message rejected",
                    extra={"symbol": self.instrument.symbol, "error": r.detail},
                )
        self._apply(r)

    # --- Planned handover --------------------------------------------------
    #
    # A second connection is opened beside the first and its messages are held.
    # Once they join on to what the first has delivered, they are applied and the
    # old connection is closed. IDs are global, so the engine sees one unbroken
    # sequence and stays LIVE.
    #
    # Each stream must join separately. Binance does not order depth, trades and
    # quotes relative to each other, so when depth has caught up a trade may
    # still be in flight on the old connection.

    def _manage_handover(self, now: float) -> None:
        primary, successor = self._primary, self._successor
        if successor is not None:
            if now - successor.started_at > self._config.handover_timeout_s:
                self._abandon_handover("timed out")
            return
        if primary is None or not primary.open:
            return
        old = now - primary.started_at >= self._config.handover_after_s
        if (old or self._handover_due) and now >= self._next_handover_at:
            self._next_handover_at = now + self._config.handover_retry_s
            self._successor = self._start_link(primary.conn_id)

    def _abandon_handover(self, reason: str) -> None:
        self._discard(self._successor)
        self._successor = None
        log.warning("handover abandoned", extra={"symbol": self.instrument.symbol, "error": reason})

    def _try_promote(self) -> None:
        successor = self._successor
        if successor is None:
            return
        overlap_s = time.monotonic() - successor.started_at
        if not streams_joined(
            successor.first_ids,
            last_depth_id=self._last_depth_id,
            last_trade_id=self._last_trade_id,
            last_quote_id=self._last_quote_id,
            quiet=overlap_s >= self._config.handover_quiet_s,
        ):
            return
        old, self._primary, self._successor = self._primary, successor, None
        self._handover_due = False
        self.counts["handovers"] += 1
        self._discard(old)
        self._note(Kind.HANDOVER, conn_id=successor.conn_id)
        log.info("connection handed over", extra={"symbol": self.instrument.symbol})
        while successor.held and self._primary is successor:
            self._feed(successor.held.popleft())

    def _log_recording_failure(self) -> None:
        if self._journal.failure and not self._recording_failure_logged:
            self._recording_failure_logged = True
            log.error(
                "recording stopped; live capture continues",
                extra={"symbol": self.instrument.symbol, "error": self._journal.failure},
            )
