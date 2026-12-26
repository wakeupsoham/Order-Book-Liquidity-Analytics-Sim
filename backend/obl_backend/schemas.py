"""Types of everything the API sends. Prices and quantities are in ordinary units,
times in microseconds since 1970 (`_us`)."""

from __future__ import annotations

from typing import Any, Literal

from pydantic import BaseModel, ConfigDict

State = Literal["CONNECTING", "BUFFERING", "SYNCING", "LIVE", "STALE", "RESYNCING", "ERROR"]
EventType = Literal[
    "LARGE_WALL",
    "WALL_ENDED",
    "LIQUIDITY_ADDITION",
    "LIQUIDITY_WITHDRAWAL",
    "POSSIBLE_MIGRATION",
    "POTENTIAL_SPOOFING_LIKE_PATTERN",
    "LIQUIDITY_ABSORPTION",
]


class Schema(BaseModel):
    model_config = ConfigDict(extra="forbid")


class Status(Schema):
    """Sent with every message. Data may be shown as live only if `valid`."""

    symbol: str
    state: State
    valid: bool
    data_age_ms: float | None
    """Since the last book update was received; null before the first."""
    exchange_ts_us: int | None
    """Exchange time of that update."""
    server_ts_us: int


class OrderBook(Status):
    type: Literal["orderbook"] = "orderbook"
    last_update_id: int | None
    bids: list[tuple[float, float]]
    """[price, quantity], best first. Empty unless `valid`."""
    asks: list[tuple[float, float]]


class BandDepth(Schema):
    bps: float
    bid_qty: float
    ask_qty: float
    complete: bool
    imbalance: float | None


class BookMetrics(Schema):
    mid: float
    spread: float
    spread_bps: float
    microprice: float
    microprice_minus_mid: float
    imbalance: list[float | None]
    weighted_imbalance: float | None
    bands: list[BandDepth]


class Concentration(Schema):
    hhi: float
    top_share: float
    largest_price: float
    largest_qty: float
    buckets: int


class WindowMetrics(Schema):
    window_s: int
    coverage: float
    spread_bps_mean: float | None
    spread_bps_stddev: float | None
    realized_vol_bps: float | None
    imbalance_mean: float | None
    imbalance_stddev: float | None
    concentration_mean: float | None
    buy_qty: float
    sell_qty: float
    buy_count: int
    sell_count: int
    large_count: int
    mean_trade_qty: float | None
    trade_imbalance: float | None
    ofi: float
    ofi_updates: int
    ofi_normalized: float | None


class Wall(Schema):
    bucket_ticks: int
    side: Literal["bid", "ask"]
    price: float
    qty: float
    peak_qty: float
    executed_qty: float
    opened_us: int


class Detector(Schema):
    bucket_ticks: int
    significant_qty: float | None
    large_qty: float | None
    walls: list[Wall]
    changes: int
    trades_matched: int
    trades_late: int
    view_errors: int


class Metrics(Schema):
    """Defined in docs/ANALYTICS_METHODOLOGY.md."""

    book: BookMetrics | None
    """Null unless the book is LIVE."""
    bid_concentration: Concentration | None
    ask_concentration: Concentration | None
    windows: list[WindowMetrics]
    detectors: list[Detector]


class Analytics(Status):
    type: Literal["analytics"] = "analytics"
    metrics: Metrics


class HistoryPoint(Schema):
    """One second. Book values are null when there was no LIVE book. Flow values
    cover the shortest configured window."""

    ts_us: int
    state: State
    mid: float | None
    spread_bps: float | None
    microprice: float | None
    imbalance: list[float | None] | None
    weighted_imbalance: float | None
    realized_vol_bps: float | None
    buy_qty: float
    sell_qty: float
    ofi: float
    ofi_normalized: float | None


class History(Status):
    points: list[HistoryPoint]


class Trade(Schema):
    id: int
    ts_us: int
    price: float
    qty: float
    side: Literal["buy", "sell"]
    """The aggressor's side."""


class Trades(Status):
    type: Literal["trades"] = "trades"
    snapshot: bool = False
    """True for the first message, which repeats recent trades."""
    trades: list[Trade]


class LiquidityEvent(Schema):
    """An inference from public data, never a statement about intent."""

    id: int
    type: EventType
    bucket_ticks: int
    side: Literal["bid", "ask"]
    price: float
    to_price: float | None
    at_us: int
    qty: float
    remaining_qty: float
    executed_qty: float
    threshold_qty: float
    cause: str
    emptied: bool
    duration_us: int
    count: int
    score: float | None


class LiquidityEvents(Status):
    type: Literal["liquidity_events"] = "liquidity_events"
    snapshot: bool = False
    events: list[LiquidityEvent]


class Heartbeat(Status):
    type: Literal["heartbeat"] = "heartbeat"


class Gap(Schema):
    type: Literal["gap"] = "gap"
    missed_messages: int


class Error(Schema):
    type: Literal["error"] = "error"
    detail: str


# --- System ----------------------------------------------------------------


class SymbolHealth(Schema):
    symbol: str
    state: State
    valid: bool
    data_age_ms: float | None
    recording: bool


class Health(Schema):
    status: Literal["ok", "degraded"]
    uptime_s: float
    symbols: list[SymbolHealth]


class Latency(Schema):
    count: int
    p50: float
    p95: float
    p99: float
    max: float


class SyncStats(Schema):
    events_applied: int
    events_ignored_old: int
    events_ignored_state: int
    events_rejected: int
    sequence_gaps: int
    resyncs: int
    responses_ignored: int
    refreshes_ok: int
    refreshes_failed: int
    audit_mismatches: int


class MarketStatus(Status):
    session_id: str
    last_update_id: int | None
    coverage_bps: float | None
    live_fraction: float
    records: int
    recording_failure: str | None
    journal_max_queue: int
    messages: int
    rejected: int
    duplicates_dropped: int
    missed_trades: int
    connections: int
    handovers: int
    snapshots_failed: int
    engine: SyncStats
    events: dict[str, int]
    handling_us: Latency | None
    """Receiving a message to finishing with it, inside this process."""
    exchange_lag_ms: Latency | None
    """Exchange timestamp to local receipt. Includes any clock difference."""
    loop_delay_ms: Latency | None
    publish_us: Latency | None
    """Building and queueing one tick's messages."""
    subscribers: dict[str, int]


class MarketStatusReport(Schema):
    symbols: list[MarketStatus]
    clients: int
    dropped_messages: int
    delivery_ms: Latency | None
    """Queueing a message to handing it to the operating system."""


class SymbolConfig(Schema):
    symbol: str
    venue: str
    session_id: str
    price_decimals: int
    qty_decimals: int


class Config(Schema):
    symbols: list[SymbolConfig]
    book_interval_ms: int
    analytics_interval_ms: int
    history_s: int
    heatmap_history_s: int
    heatmap: dict[str, Any]
    analytics: dict[str, Any]


class SessionSummary(Schema):
    session_id: str
    status: str
    venue: str
    symbol: str
    started_at: str
    ended_at: str | None
    records: int | None
    size_bytes: int


class SessionList(Schema):
    sessions: list[SessionSummary]
    unreadable: int
    """Directories that look like sessions but have no usable session.json."""


class SessionDetail(SessionSummary):
    metadata: dict[str, Any]
    """The session's own session.json."""
