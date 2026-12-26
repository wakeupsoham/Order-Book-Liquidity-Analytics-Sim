from collections.abc import Sequence
from typing import Literal, TypedDict

ANALYTICS_VERSION: int

def parse_decimal(text: str, decimals: int) -> int: ...
def decimals_from_increment(text: str) -> int: ...
def format_decimal(value: int, decimals: int) -> str: ...

class Levels:
    @staticmethod
    def from_strings(
        pairs: Sequence[Sequence[str]], price_decimals: int, qty_decimals: int
    ) -> Levels: ...
    @staticmethod
    def from_ints(prices: Sequence[int], qtys: Sequence[int]) -> Levels: ...
    @property
    def prices(self) -> list[int]: ...
    @property
    def qtys(self) -> list[int]: ...
    def __len__(self) -> int: ...

class SyncConfig:
    stale_after: int
    reconnect_after: int
    connect_timeout: int
    snapshot_timeout: int
    backoff_base: int
    backoff_max: int
    error_retry: int
    stable_after: int
    max_failures: int
    max_buffered: int
    history: int
    refresh_interval: int
    min_refresh_spacing: int
    min_coverage_bps: float
    def __init__(self) -> None: ...

class MetricsConfig:
    imbalance_levels: list[int]
    depth_bands_bps: list[float]
    weight_half_life_bps: float
    weight_band_bps: float
    def __init__(self) -> None: ...

class DetectorConfig:
    band_bps: float
    holdback_ms: int
    baseline_s: int
    warmup_s: int
    significant_quantile: float
    large_quantile: float
    min_qty: int
    local_ratio: float
    local_neighbours: int
    wall_persistence_ms: int
    wall_exit_ratio: float
    consumed_ratio: float
    cancelled_ratio: float
    migration_window_ms: int
    migration_distance_bps: float
    migration_similarity: float
    spoof_max_life_ms: int
    spoof_max_executed: float
    spoof_max_mid_move_bps: float
    spoof_zone_bps: float
    spoof_lookback_ms: int
    spoof_min_repeats: int
    spoof_cooldown_ms: int
    absorption_volume_ratio: float
    absorption_retained: float
    absorption_flow_share: float
    absorption_gap_ms: int
    absorption_window_ms: int
    def __init__(self) -> None: ...

class AnalyticsConfig:
    metrics: MetricsConfig
    detector: DetectorConfig
    bucket_ticks: list[int]
    auto_bucket_bps: float
    windows_s: list[int]
    sample_ms: int
    return_ms: int
    rolling_levels: int
    concentration_band_bps: float
    large_trade_multiple: float
    large_trade_min_history: int
    def __init__(self) -> None: ...

class Transition:
    @property
    def from_state(self) -> str: ...
    @property
    def to_state(self) -> str: ...
    @property
    def reason(self) -> str: ...
    @property
    def at(self) -> int: ...

class ConnectAction:
    @property
    def conn_id(self) -> int: ...

class SnapshotAction:
    @property
    def request_id(self) -> int: ...
    @property
    def refresh(self) -> bool: ...

class Step:
    @property
    def transitions(self) -> list[Transition]: ...
    @property
    def actions(self) -> list[ConnectAction | SnapshotAction]: ...

class BookView:
    @property
    def valid(self) -> bool: ...
    @property
    def last_update_id(self) -> int: ...
    @property
    def bids(self) -> Levels: ...
    @property
    def asks(self) -> Levels: ...
    @property
    def bid_levels(self) -> int: ...
    @property
    def ask_levels(self) -> int: ...
    @property
    def coverage_bps(self) -> float | None: ...

class BandDepth(TypedDict):
    bps: float
    bid_qty: int
    ask_qty: int
    complete: bool
    imbalance: float | None

class BookMetrics(TypedDict):
    mid: float
    spread: int
    spread_bps: float
    microprice: float
    microprice_minus_mid: float
    imbalance: list[float | None]
    weighted_imbalance: float | None
    bands: list[BandDepth]

class Concentration(TypedDict):
    hhi: float
    top_share: float
    largest_price: int
    largest_qty: int
    buckets: int

class WindowMetrics(TypedDict):
    window_s: int
    coverage: float
    spread_bps_mean: float | None
    spread_bps_stddev: float | None
    realized_vol_bps: float | None
    imbalance_mean: float | None
    imbalance_stddev: float | None
    concentration_mean: float | None
    buy_qty: int
    sell_qty: int
    buy_count: int
    sell_count: int
    large_count: int
    mean_trade_qty: float | None
    trade_imbalance: float | None
    ofi: int
    ofi_updates: int
    ofi_normalized: float | None

class Wall(TypedDict):
    bucket_ticks: int
    side: Literal["bid", "ask"]
    price: int
    qty: int
    peak_qty: int
    executed_qty: int
    opened_us: int

class DetectorView(TypedDict):
    bucket_ticks: int
    significant_qty: int | None
    large_qty: int | None
    walls: list[Wall]
    changes: int
    trades_matched: int
    trades_late: int
    view_errors: int

class Metrics(TypedDict):
    book: BookMetrics | None
    bid_concentration: Concentration | None
    ask_concentration: Concentration | None
    windows: list[WindowMetrics]
    detectors: list[DetectorView]

class LiquidityEvent(TypedDict):
    type: str
    bucket_ticks: int
    side: Literal["bid", "ask"]
    price: int
    to_price: int | None
    at_us: int
    qty: int
    remaining_qty: int
    executed_qty: int
    threshold_qty: int
    cause: str
    emptied: bool
    duration_us: int
    count: int
    score: float | None

class HeatmapConfig:
    column_ms: int
    bin_bps: float
    band_bps: float
    def __init__(self) -> None: ...

class HeatmapColumn:
    @property
    def index(self) -> int: ...
    @property
    def start_ns(self) -> int: ...
    @property
    def end_ns(self) -> int: ...
    @property
    def bin_ticks(self) -> int: ...
    @property
    def best_bid(self) -> int: ...
    @property
    def best_ask(self) -> int: ...
    @property
    def bid_first_bin(self) -> int: ...
    @property
    def bid_rows(self) -> int: ...
    @property
    def ask_first_bin(self) -> int: ...
    @property
    def ask_rows(self) -> int: ...
    def cells(self, lot_size: float) -> bytes: ...

class SymbolEngine:
    def __init__(
        self,
        sync: SyncConfig = ...,
        analytics: AnalyticsConfig = ...,
        heatmap: HeatmapConfig | None = None,
    ) -> None: ...
    def start(self, now: int) -> Step: ...
    def on_connected(self, conn_id: int, now: int) -> Step: ...
    def on_disconnected(self, conn_id: int, now: int) -> Step: ...
    def on_depth(
        self,
        first_id: int,
        last_id: int,
        exchange_ts_us: int | None,
        bids: Levels,
        asks: Levels,
        now: int,
    ) -> Step: ...
    def on_depth_rejected(self, now: int) -> Step: ...
    def on_snapshot(
        self,
        request_id: int,
        last_update_id: int,
        limit: int,
        bids: Levels,
        asks: Levels,
        now: int,
    ) -> Step: ...
    def on_snapshot_failed(self, request_id: int, now: int) -> Step: ...
    def on_tick(self, now: int) -> Step: ...
    def on_trade(
        self, price: int, qty: int, trade_ts_us: int, buyer_is_maker: bool, now: int
    ) -> None: ...
    def on_quote(self, bids: Levels, asks: Levels, now: int) -> None: ...
    def metrics(self) -> Metrics: ...
    def take_events(self) -> list[LiquidityEvent]: ...
    def take_heatmap_columns(self) -> list[HeatmapColumn]: ...
    def analytics_digest(self) -> int: ...
    @property
    def state(self) -> str: ...
    @property
    def valid(self) -> bool: ...
    def view(self, n: int) -> BookView | None: ...
    def digest(self) -> int: ...
    def stats(self) -> dict[str, int]: ...
