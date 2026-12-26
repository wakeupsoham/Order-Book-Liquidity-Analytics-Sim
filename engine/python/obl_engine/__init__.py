"""Python bindings for the C++ order book engine."""

from typing import TYPE_CHECKING

from ._core import (
    ANALYTICS_VERSION,
    AnalyticsConfig,
    BookView,
    ConnectAction,
    DetectorConfig,
    HeatmapColumn,
    HeatmapConfig,
    Levels,
    MetricsConfig,
    SnapshotAction,
    Step,
    SymbolEngine,
    SyncConfig,
    Transition,
    decimals_from_increment,
    format_decimal,
    parse_decimal,
)

if TYPE_CHECKING:  # shapes of returned dictionaries, described only in the stubs
    from ._core import LiquidityEvent as LiquidityEvent
    from ._core import Metrics as Metrics

__all__ = [
    "ANALYTICS_VERSION",
    "AnalyticsConfig",
    "BookView",
    "ConnectAction",
    "DetectorConfig",
    "HeatmapColumn",
    "HeatmapConfig",
    "Levels",
    "MetricsConfig",
    "SnapshotAction",
    "Step",
    "SymbolEngine",
    "SyncConfig",
    "Transition",
    "decimals_from_increment",
    "format_decimal",
    "parse_decimal",
]
