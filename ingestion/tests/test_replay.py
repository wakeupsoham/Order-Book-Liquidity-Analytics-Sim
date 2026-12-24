"""Verification must fail when a recording does not match what happened live."""

from __future__ import annotations

from dataclasses import replace
from pathlib import Path

import pytest
from obl_engine import Levels, SnapshotAction, SyncConfig
from obl_ingestion.driver import EngineDriver
from obl_ingestion.journal import JournalError, JournalWriter, write_json_atomic
from obl_ingestion.records import SCHEMA_VERSION, Kind, Record
from obl_ingestion.replay import config_to_dict, verify_session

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
        add(Kind.CHECKPOINT, state=driver.sync.state, digest=driver.sync.digest())
    assert driver.sync.valid
    return out


def save(directory: Path, records: list[Record], **meta: object) -> Path:
    base = {
        "schema_version": SCHEMA_VERSION,
        "session_id": "test",
        "status": "complete",
        "sync_config": config_to_dict(SyncConfig()),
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


def test_one_altered_quantity_is_detected(tmp_path: Path) -> None:
    records = make_session()
    index = next(i for i, r in enumerate(records) if r.last_id == 20)
    records[index] = replace(records[index], bids=Levels.from_ints([90], [21]))
    report = verify_session(save(tmp_path, records))
    assert not report.ok
    assert report.first_mismatch_seq == index + 1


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
