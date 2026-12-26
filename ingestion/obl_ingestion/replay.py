"""Replays a recorded session and checks it against its own checkpoints."""

from __future__ import annotations

import json
from collections import Counter
from collections.abc import Callable
from dataclasses import asdict, dataclass, field
from pathlib import Path
from typing import TYPE_CHECKING, Any

from obl_engine import (
    ANALYTICS_VERSION,
    AnalyticsConfig,
    DetectorConfig,
    HeatmapConfig,
    MetricsConfig,
    SymbolEngine,
    SyncConfig,
)

from .driver import EngineDriver
from .journal import JournalError, read_records
from .records import SCHEMA_VERSION, Kind, Record

if TYPE_CHECKING:
    from obl_engine import LiquidityEvent

Config = SyncConfig | AnalyticsConfig | MetricsConfig | DetectorConfig | HeatmapConfig


def config_to_dict(config: Config) -> dict[str, Any]:
    """Every setting, nested as the engine nests them."""
    out: dict[str, Any] = {}
    for name in dir(config):
        if not name.startswith("_"):
            value = getattr(config, name)
            nested = isinstance(value, MetricsConfig | DetectorConfig)
            out[name] = config_to_dict(value) if nested else value
    return out


class ConfigError(ValueError):
    """A setting is unknown, of the wrong type or out of range."""


def update_config(config: Config, values: dict[str, Any]) -> None:
    """Overwrite some settings, nested as in `config_to_dict`."""
    for name, value in values.items():
        if name.startswith("_") or not hasattr(config, name):
            raise ConfigError(f"unknown setting {name!r}")
        current = getattr(config, name)
        if isinstance(current, MetricsConfig | DetectorConfig):
            if not isinstance(value, dict):
                raise ConfigError(f"{name!r} must be an object")
            update_config(current, value)
            setattr(config, name, current)
            continue
        try:
            setattr(config, name, value)
        except TypeError as exc:
            raise ConfigError(f"wrong type for {name!r}: {value!r}") from exc


def analytics_config(*changes: dict[str, Any]) -> AnalyticsConfig:
    """The default analytics settings with changes applied in turn."""
    config = AnalyticsConfig()
    for values in changes:
        update_config(config, values)
    try:
        SymbolEngine(analytics=config)
    except ValueError as exc:
        raise ConfigError(str(exc)) from exc
    return config


def heatmap_config(changes: dict[str, Any]) -> HeatmapConfig:
    """The default heat map settings with changes applied."""
    config = HeatmapConfig()
    update_config(config, changes)
    try:
        SymbolEngine(heatmap=config)
    except ValueError as exc:
        raise ConfigError(str(exc)) from exc
    return config


@dataclass(slots=True)
class ReplayReport:
    session_id: str
    complete: bool
    """The session was closed cleanly with nothing left unrecorded."""
    records: int = 0
    checkpoints: int = 0
    live_checkpoints: int = 0
    mismatches: int = 0
    first_mismatch_seq: int | None = None
    analytics_checked: bool = False
    """False if the recording predates the analytics, or used another version of
    them. Its book is still checked."""
    final_state: str = ""
    final_digest: int = 0
    kinds: dict[str, int] = field(default_factory=dict)
    stats: dict[str, int] = field(default_factory=dict)
    events: dict[str, int] = field(default_factory=dict)
    """Liquidity events found, by type."""

    @property
    def ok(self) -> bool:
        return self.checkpoints > 0 and self.mismatches == 0

    def to_dict(self) -> dict[str, Any]:
        return {"ok": self.ok, **asdict(self)}


def load_metadata(directory: Path) -> dict[str, Any]:
    try:
        meta: dict[str, Any] = json.loads((directory / "session.json").read_text())
    except (OSError, ValueError) as exc:
        raise JournalError(f"no readable session.json in {directory}: {exc}") from exc
    if meta.get("schema_version") not in (1, SCHEMA_VERSION):
        raise JournalError(f"unsupported schema version {meta.get('schema_version')}")
    return meta


Observer = Callable[[Record, EngineDriver, "list[LiquidityEvent]"], None]


def verify_session(
    directory: Path,
    observer: Observer | None = None,
    overrides: dict[str, Any] | None = None,
) -> ReplayReport:
    """Rebuild everything from the recorded inputs alone and compare it with what
    the live engine recorded at every checkpoint: state, book hash and, unless
    analytics settings are overridden, the hash of events and flow totals.
    `overrides` tries other analytics settings on the same data."""
    meta = load_metadata(directory)
    sync = SyncConfig()
    try:
        update_config(sync, meta["sync_config"])
        recorded = meta.get("analytics_config", {})
        analytics_config(recorded)
    except (KeyError, ConfigError) as exc:
        raise JournalError(f"unusable settings in session.json: {exc}") from exc
    driver = EngineDriver(sync, analytics_config(recorded, overrides or {}))
    engine = driver.engine
    report = ReplayReport(meta["session_id"], complete=meta["status"] == "complete")
    report.analytics_checked = meta.get("analytics_version") == ANALYTICS_VERSION and not overrides
    events: Counter[str] = Counter()
    for record in read_records(directory):
        report.records += 1
        report.kinds[record.kind] = report.kinds.get(record.kind, 0) + 1
        driver.apply(record)
        found = engine.take_events()
        events.update(e["type"] for e in found)
        if observer is not None:
            observer(record, driver, found)
        if record.kind is Kind.CHECKPOINT:
            report.checkpoints += 1
            if record.state == "LIVE":
                report.live_checkpoints += 1
            same = (record.state, record.digest) == (engine.state, engine.digest())
            if report.analytics_checked:
                same = same and record.analytics_digest == engine.analytics_digest()
            if not same:
                report.mismatches += 1
                if report.first_mismatch_seq is None:
                    report.first_mismatch_seq = record.seq
    report.final_state = engine.state
    report.final_digest = engine.digest()
    report.stats = engine.stats()
    report.events = dict(sorted(events.items()))
    return report
