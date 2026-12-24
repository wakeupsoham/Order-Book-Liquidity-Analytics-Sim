"""Replays a recorded session and checks it against its own checkpoints."""

from __future__ import annotations

import json
from dataclasses import asdict, dataclass, field
from pathlib import Path
from typing import Any

from obl_engine import SyncConfig

from .driver import EngineDriver
from .journal import JournalError, read_records
from .records import SCHEMA_VERSION, Kind

_CONFIG_FIELDS = (
    "stale_after",
    "reconnect_after",
    "connect_timeout",
    "snapshot_timeout",
    "backoff_base",
    "backoff_max",
    "error_retry",
    "stable_after",
    "max_failures",
    "max_buffered",
    "history",
    "refresh_interval",
    "min_refresh_spacing",
    "min_coverage_bps",
)


def config_to_dict(config: SyncConfig) -> dict[str, float]:
    return {name: getattr(config, name) for name in _CONFIG_FIELDS}


def config_from_dict(values: dict[str, Any]) -> SyncConfig:
    config = SyncConfig()
    for name in _CONFIG_FIELDS:
        setattr(config, name, values[name])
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
    final_state: str = ""
    final_digest: int = 0
    kinds: dict[str, int] = field(default_factory=dict)
    stats: dict[str, int] = field(default_factory=dict)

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
    if meta.get("schema_version") != SCHEMA_VERSION:
        raise JournalError(f"unsupported schema version {meta.get('schema_version')}")
    return meta


def verify_session(directory: Path) -> ReplayReport:
    """Rebuild the book from the recorded inputs alone and compare its state and
    hash with what the live engine recorded at every checkpoint."""
    meta = load_metadata(directory)
    driver = EngineDriver(config_from_dict(meta["sync_config"]))
    report = ReplayReport(meta["session_id"], complete=meta["status"] == "complete")
    for record in read_records(directory):
        report.records += 1
        report.kinds[record.kind] = report.kinds.get(record.kind, 0) + 1
        driver.apply(record)
        if record.kind is Kind.CHECKPOINT:
            report.checkpoints += 1
            if record.state == "LIVE":
                report.live_checkpoints += 1
            if (record.state, record.digest) != (driver.sync.state, driver.sync.digest()):
                report.mismatches += 1
                if report.first_mismatch_seq is None:
                    report.first_mismatch_seq = record.seq
    report.final_state = driver.sync.state
    report.final_digest = driver.sync.digest()
    report.stats = driver.sync.stats()
    return report
