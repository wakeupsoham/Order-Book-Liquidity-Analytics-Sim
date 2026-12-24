"""Verification must fail when a recording does not match what happened live."""

from __future__ import annotations

import json
from dataclasses import replace
from pathlib import Path
from typing import Any

import pytest
from obl_engine import ANALYTICS_VERSION, AnalyticsConfig, Levels, SnapshotAction, SyncConfig
from obl_ingestion.analysis import analyze_session
from obl_ingestion.driver import EngineDriver
from obl_ingestion.journal import JournalError, JournalWriter, write_json_atomic
from obl_ingestion.records import SCHEMA_VERSION, Kind, Record
from obl_ingestion.replay import ConfigError, config_to_dict, verify_session

EMPTY = Levels.from_ints([], [])


def make_session() -> list[Record]:
    driver = EngineDriver()
    out: list[Record] = []

    def add(kind: Kind, **values: object) -> None:
        seq = len(out)
        r = Record(kind=kind, seq=seq, recv_wall_us=seq, recv_mono_ns=seq * 1000, **values)  # type: ignore[arg-type]
        driver.apply(r)
        out.append(r)

    def depth(i: int, bids: Levels) -> None:
        add(Kind.DEPTH, first_id=i, last_id=i, exchange_ts_us=i, bids=bids, asks=EMPTY)

    add(Kind.START)
    add(Kind.CONNECTED, conn_id=1)
    depth(10, EMPTY)
    bids, asks = Levels.from_ints([99], [5]), Levels.from_ints([101], [5])
    add(Kind.SNAPSHOT, request_id=1, last_id=10, snapshot_limit=5000, bids=bids, asks=asks)
    for i in range(11, 30):
        depth(i, Levels.from_ints([90], [i]))
        quote = Levels.from_ints([99], [i])
        add(Kind.BOOK_TICKER, last_id=i, bids=quote, asks=asks)
        add(
            Kind.TRADE, trade_id=i, first_id=i, last_id=i, price=101, qty=i,
            trade_ts_us=i, buyer_is_maker=False,
        )  # fmt: skip
        engine = driver.engine
        add(
            Kind.CHECKPOINT,
            state=engine.state,
            digest=engine.digest(),
            analytics_digest=engine.analytics_digest(),
        )
    assert driver.engine.valid
    return out


def save(directory: Path, records: list[Record], **meta: object) -> Path:
    base = {
        "schema_version": SCHEMA_VERSION,
        "session_id": "test",
        "status": "complete",
        "price_decimals": 1,
        "qty_decimals": 2,
        "sync_config": config_to_dict(SyncConfig()),
        "analytics_version": ANALYTICS_VERSION,
        "analytics_config": config_to_dict(AnalyticsConfig()),
    }
    write_json_atomic(directory / "session.json", base | meta)
    journal = JournalWriter(directory)
    for r in records:
        journal.append(r)
    journal.close()
    assert journal.failure is None
    return directory


def test_a_faithful_recording_verifies(tmp_path: Path) -> None:
    report = verify_session(save(tmp_path, make_session()))
    assert report.ok
    assert (report.checkpoints, report.live_checkpoints) == (19, 19)
    assert report.analytics_checked


def test_one_altered_quantity_is_detected(tmp_path: Path) -> None:
    records = make_session()
    index = next(i for i, r in enumerate(records) if r.last_id == 20)
    records[index] = replace(records[index], bids=Levels.from_ints([90], [21]))
    report = verify_session(save(tmp_path, records))
    assert not report.ok
    assert report.first_mismatch_seq == index + 3


def test_a_recording_without_checkpoints_proves_nothing(tmp_path: Path) -> None:
    assert not verify_session(save(tmp_path, make_session()[:4])).ok


def test_an_unknown_schema_is_refused(tmp_path: Path) -> None:
    with pytest.raises(JournalError, match="schema version"):
        verify_session(save(tmp_path, [], schema_version=99))


def test_a_failed_snapshot_is_retried_at_once_not_after_a_timeout() -> None:
    driver = EngineDriver()
    first = make_session()[:3]
    for r in first:
        driver.apply(r)
    failed = Record(kind=Kind.SNAPSHOT_FAILED, recv_wall_us=9, recv_mono_ns=9_000, request_id=1)
    step = driver.apply(failed)
    assert step is not None
    (action,) = step.actions
    assert isinstance(action, SnapshotAction) and action.request_id == 2


@pytest.mark.parametrize("kind", [Kind.TRADE, Kind.BOOK_TICKER])
def test_an_altered_trade_or_quote_is_detected(tmp_path: Path, kind: Kind) -> None:
    records = make_session()
    index = [i for i, r in enumerate(records) if r.kind is kind][5]
    change: dict[str, Any] = (
        {"qty": 999} if kind is Kind.TRADE else {"bids": Levels.from_ints([99], [999])}
    )
    records[index] = replace(records[index], **change)
    report = verify_session(save(tmp_path, records))
    assert not report.ok
    assert report.first_mismatch_seq is not None and report.first_mismatch_seq > index


def test_recordings_without_analytics_still_check_the_book(tmp_path: Path) -> None:
    records = [replace(r, analytics_digest=None) for r in make_session()]
    old = {"schema_version": 1, "analytics_version": None, "analytics_config": {}}
    report = verify_session(save(tmp_path, records, **old))
    assert report.ok and not report.analytics_checked


def test_analysis_exports_ordinary_units(tmp_path: Path) -> None:
    records = make_session()
    tick = Record(
        kind=Kind.TICK, seq=len(records), recv_wall_us=1, recv_mono_ns=len(records) * 1000
    )
    session = tmp_path / "session"
    session.mkdir()
    save(session, [*records, tick])
    report = analyze_session(session, tmp_path / "out", 1.0)
    assert report["ok"]
    (row,) = [json.loads(x) for x in (tmp_path / "out/metrics.jsonl").read_text().splitlines()]
    assert row["state"] == "LIVE"
    assert row["book"]["mid"] == 10.0  # 100 ticks of 0.1
    assert row["book"]["spread"] == 0.2
    window = row["windows"][0]
    assert window["buy_qty"] == sum(range(11, 30)) / 100  # lots of 0.01
    assert window["buy_count"] == 19
    assert window["ofi"] == 0.18  # the bid grew from 11 to 29 lots
    assert row["detectors"][0]["large_qty"] is None  # far too short to warm up


def test_overrides_are_reported_as_unchecked(tmp_path: Path) -> None:
    session = save(tmp_path, make_session())
    report = verify_session(session, overrides={"detector": {"band_bps": 5.0}})
    assert report.ok and not report.analytics_checked
    with pytest.raises(ConfigError):
        verify_session(session, overrides={"nope": 1})
