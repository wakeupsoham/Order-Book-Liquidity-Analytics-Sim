from __future__ import annotations

import time
from pathlib import Path

import pytest
from obl_engine import Levels
from obl_ingestion.journal import JournalError, JournalWriter, read_records, recover
from obl_ingestion.records import Kind, Record


def record(seq: int) -> Record:
    if seq % 3 == 0:
        return Record(
            kind=Kind.DEPTH, seq=seq, recv_wall_us=seq, recv_mono_ns=seq, exchange_ts_us=seq,
            conn_id=1, first_id=seq, last_id=seq, bids=Levels.from_ints([99, 98], [1, 0]),
            asks=Levels.from_ints([], []),
        )  # fmt: skip
    if seq % 3 == 1:
        return Record(
            kind=Kind.TRADE, seq=seq, recv_wall_us=seq, recv_mono_ns=seq, trade_id=seq,
            price=5, qty=6, buyer_is_maker=False,
        )  # fmt: skip
    return Record(
        kind=Kind.CHECKPOINT, seq=seq, recv_wall_us=seq, recv_mono_ns=seq, state="LIVE",
        digest=2**64 - 1,
    )  # fmt: skip


def write(directory: Path, count: int, **options: float) -> JournalWriter:
    journal = JournalWriter(directory, **options)  # type: ignore[arg-type]
    for i in range(count):
        journal.append(record(i))
    journal.close()
    return journal


def test_round_trip(tmp_path: Path) -> None:
    journal = write(tmp_path, 5_000)
    assert journal.failure is None
    assert journal.rows_written == 5_000
    assert list(read_records(tmp_path)) == [record(i) for i in range(5_000)]
    assert [p.name for p in tmp_path.iterdir()] == ["000000.parquet"]


def test_rotation_keeps_order(tmp_path: Path) -> None:
    journal = JournalWriter(tmp_path, rotate_s=0.05, flush_s=0.01)
    for i in range(60):
        journal.append(record(i))
        time.sleep(0.005)
    journal.close()
    assert len(list(tmp_path.glob("*.parquet"))) > 2
    assert not list(tmp_path.glob("*.arrows"))
    assert [r.seq for r in read_records(tmp_path)] == list(range(60))


@pytest.fixture
def crashed(tmp_path: Path) -> Path:
    """An unfinished segment, as left by a killed process."""
    journal = JournalWriter(tmp_path, flush_s=0.01)
    for i in range(300):
        journal.append(record(i))
        if i % 100 == 99:
            time.sleep(0.05)
    data = (tmp_path / "000000.arrows").read_bytes()
    journal.close()
    (tmp_path / "000000.parquet").unlink()
    (tmp_path / "000000.arrows").write_bytes(data)
    return tmp_path


def test_a_crashed_session_is_readable_and_recoverable(crashed: Path) -> None:
    assert [r.seq for r in read_records(crashed)] == list(range(300))
    assert recover(crashed) == {"000000": 300}
    assert sorted(p.name for p in crashed.iterdir()) == ["000000.damaged", "000000.parquet"]
    assert [r.seq for r in read_records(crashed)] == list(range(300))
    assert recover(crashed) == {}


@pytest.mark.parametrize("cut", [1, 100, 5_000])
def test_a_torn_write_loses_only_the_tail(crashed: Path, cut: int) -> None:
    path = crashed / "000000.arrows"
    path.write_bytes(path.read_bytes()[:-cut])
    survivors = [r.seq for r in read_records(crashed)]
    assert survivors == list(range(len(survivors)))
    assert 0 < len(survivors) < 300
    recover(crashed)
    assert path.with_suffix(".damaged").exists()  # the evidence is kept
    assert [r.seq for r in read_records(crashed)] == survivors


def test_a_missing_segment_is_an_error(tmp_path: Path) -> None:
    journal = JournalWriter(tmp_path, rotate_s=0.05, flush_s=0.01)
    for i in range(60):
        journal.append(record(i))
        time.sleep(0.005)
    journal.close()
    (tmp_path / "000001.parquet").unlink()
    with pytest.raises(JournalError, match="expected record"):
        list(read_records(tmp_path))


def test_a_full_queue_stops_recording_without_holes(tmp_path: Path) -> None:
    journal = JournalWriter(tmp_path, max_queue=10)
    for i in range(20_000):
        journal.append(record(i))
    journal.close()
    assert journal.failure is not None and "behind" in journal.failure
    seqs = [r.seq for r in read_records(tmp_path)]
    assert seqs == list(range(len(seqs)))


def test_a_disk_error_is_reported(tmp_path: Path) -> None:
    journal = JournalWriter(tmp_path / "missing")
    journal.close()
    assert journal.failure is not None and "FileNotFoundError" in journal.failure
    journal.append(record(0))  # must not raise into the capture path
