"""Durable, ordered recording of a session.

Records are appended to an Arrow IPC stream, which stays readable up to its last
complete batch if the process dies. Finished segments are compacted to Parquet.

A session directory holds:
    session.json      metadata, including everything replay needs
    000000.parquet    finished segments
    000001.arrows     the segment being written
"""

from __future__ import annotations

import json
import os
import queue
import threading
import time
from collections.abc import Iterator
from dataclasses import fields
from pathlib import Path
from typing import Any

import pyarrow as pa
import pyarrow.parquet as pq
from obl_engine import Levels

from .records import Kind, Record

_SCHEMA = pa.schema(
    [
        ("seq", pa.int64()),
        ("kind", pa.string()),
        ("recv_wall_us", pa.int64()),
        ("recv_mono_ns", pa.int64()),
        ("exchange_ts_us", pa.int64()),
        ("conn_id", pa.int64()),
        ("request_id", pa.int64()),
        ("first_id", pa.int64()),
        ("last_id", pa.int64()),
        ("bid_prices", pa.list_(pa.int64())),
        ("bid_qtys", pa.list_(pa.int64())),
        ("ask_prices", pa.list_(pa.int64())),
        ("ask_qtys", pa.list_(pa.int64())),
        ("snapshot_limit", pa.int64()),
        ("trade_id", pa.int64()),
        ("price", pa.int64()),
        ("qty", pa.int64()),
        ("trade_ts_us", pa.int64()),
        ("buyer_is_maker", pa.bool_()),
        ("state", pa.string()),
        ("digest", pa.uint64()),
        ("analytics_digest", pa.uint64()),
        ("detail", pa.string()),
    ]
)
_SCHEMA_V1 = _SCHEMA.remove(_SCHEMA.get_field_index("analytics_digest"))
_SCALARS = [f.name for f in fields(Record) if f.name not in ("kind", "bids", "asks")]


class JournalError(Exception):
    pass


# --- Conversion ------------------------------------------------------------


def _to_batch(records: list[Record]) -> pa.RecordBatch:
    columns: dict[str, list[Any]] = {n: [getattr(r, n) for r in records] for n in _SCALARS}
    columns["kind"] = [r.kind.value for r in records]
    for side in ("bid", "ask"):
        levels: list[Levels | None] = [getattr(r, side + "s") for r in records]
        columns[side + "_prices"] = [None if x is None else x.prices for x in levels]
        columns[side + "_qtys"] = [None if x is None else x.qtys for x in levels]
    return pa.RecordBatch.from_pydict(columns, schema=_SCHEMA)


def _from_batch(batch: pa.RecordBatch) -> Iterator[Record]:
    for row in batch.to_pylist():
        sides: dict[str, Any] = {}
        for side in ("bid", "ask"):
            prices, qtys = row.pop(side + "_prices"), row.pop(side + "_qtys")
            sides[side + "s"] = None if prices is None else Levels.from_ints(prices, qtys)
        yield Record(kind=Kind(row.pop("kind")), **row, **sides)


# --- Files -----------------------------------------------------------------


def write_json_atomic(path: Path, value: dict[str, Any]) -> None:
    tmp = path.with_suffix(".tmp")
    with tmp.open("w") as f:
        json.dump(value, f, indent=2)
        f.write("\n")
        f.flush()
        os.fsync(f.fileno())
    tmp.replace(path)


def _read_stream(path: Path) -> tuple[list[pa.RecordBatch], bool]:
    """Every complete batch, and whether the stream was cleanly finished."""
    batches: list[pa.RecordBatch] = []
    size = path.stat().st_size
    with path.open("rb") as f:
        try:
            reader = pa.ipc.open_stream(f)
            if reader.schema not in (_SCHEMA, _SCHEMA_V1):
                raise JournalError(f"{path.name} has an unexpected schema")
            while True:
                try:
                    batches.append(reader.read_next_batch())
                except StopIteration:
                    break
        except (pa.ArrowInvalid, OSError, EOFError):
            return batches, False
        # Arrow also stops quietly at a cut between batches; a finished stream
        # ends with an explicit 8-byte end marker.
        f.seek(max(0, size - 8))
        return batches, f.read() == b"\xff\xff\xff\xff\x00\x00\x00\x00"


def _compact(path: Path, batches: list[pa.RecordBatch]) -> None:
    """Write batches as Parquet beside `path`, verified before it is renamed."""
    table = pa.Table.from_batches(batches).combine_chunks()
    target = path.with_suffix(".parquet")
    tmp = path.with_suffix(".parquet.tmp")
    pq.write_table(table, tmp, compression="zstd", row_group_size=20_000)
    with tmp.open("rb") as f:
        os.fsync(f.fileno())
    if not pq.read_table(tmp).equals(table):
        raise JournalError(f"{tmp.name} does not match its source")
    tmp.replace(target)


class JournalWriter:
    """Writes records on its own thread, so disk stalls cannot delay the feed.

    Capture has priority over recording. If writing fails or falls too far
    behind, recording stops for good and `failure` says why. What is on disk is
    then an unbroken prefix of the session, never a recording with a hole in it.
    """

    def __init__(
        self,
        directory: Path,
        *,
        rotate_s: float = 300.0,
        flush_s: float = 1.0,
        flush_rows: int = 2_000,
        max_queue: int = 50_000,
    ) -> None:
        self._dir = directory
        self._rotate_s = rotate_s
        self._flush_s = flush_s
        self._flush_rows = flush_rows
        self._queue: queue.Queue[Record | None] = queue.Queue(maxsize=max_queue)
        self._failure: str | None = None
        self.rows_written = 0
        self.max_depth = 0
        self._thread = threading.Thread(target=self._run, name="journal", daemon=True)
        self._thread.start()

    @property
    def failure(self) -> str | None:
        return self._failure

    def append(self, record: Record) -> None:
        if self._failure is not None:
            return
        try:
            self._queue.put_nowait(record)
        except queue.Full:
            self._failure = "the disk writer fell too far behind"
        self.max_depth = max(self.max_depth, self._queue.qsize())

    def close(self) -> None:
        """Blocks until everything accepted is on disk. Call it off the event loop."""
        while self._thread.is_alive():
            try:
                self._queue.put(None, timeout=0.5)
                break
            except queue.Full:
                continue
        self._thread.join()

    def _run(self) -> None:
        try:
            self._write_segments()
        except Exception as exc:  # any failure must surface as `failure`, not vanish
            self._failure = f"{type(exc).__name__}: {exc}"

    def _write_segments(self) -> None:
        index = 0
        while self._write_segment(self._dir / f"{index:06d}.arrows"):
            index += 1

    def _write_segment(self, path: Path) -> bool:
        """Write one segment. Returns False once the journal has been closed."""
        batches: list[pa.RecordBatch] = []
        pending: list[Record] = []
        more = True
        started = last_flush = time.monotonic()
        with path.open("xb") as f, pa.ipc.new_stream(f, _SCHEMA) as stream:
            while more and time.monotonic() - started < self._rotate_s:
                try:
                    record = self._queue.get(timeout=self._flush_s / 4)
                except queue.Empty:
                    pass
                else:
                    if record is None:
                        more = False
                    else:
                        pending.append(record)
                due = time.monotonic() - last_flush >= self._flush_s
                if pending and (due or not more or len(pending) >= self._flush_rows):
                    self._flush(f, stream, pending, batches)
                    pending = []
                if due:
                    last_flush = time.monotonic()
            if pending:
                self._flush(f, stream, pending, batches)
        if batches:
            _compact(path, batches)
        path.unlink()  # its contents are now verified Parquet, or it was empty
        return more

    def _flush(
        self, f: Any, stream: Any, pending: list[Record], batches: list[pa.RecordBatch]
    ) -> None:
        batch = _to_batch(pending)
        stream.write_batch(batch)
        f.flush()
        batches.append(batch)
        self.rows_written += len(pending)


# --- Reading ---------------------------------------------------------------


def _segments(directory: Path) -> list[Path]:
    """One file per segment, in order, preferring verified Parquet."""
    chosen: dict[str, Path] = {p.stem: p for p in directory.glob("[0-9]*.arrows")}
    chosen.update({p.stem: p for p in directory.glob("[0-9]*.parquet")})
    return [chosen[k] for k in sorted(chosen)]


def read_records(directory: Path) -> Iterator[Record]:
    """All readable records in order. Raises JournalError if any are missing."""
    expected = 0
    for path in _segments(directory):
        if path.suffix == ".parquet":
            batches: Iterator[pa.RecordBatch] = pq.ParquetFile(path).iter_batches(2_000)
        else:
            batches = iter(_read_stream(path)[0])
        for batch in batches:
            for record in _from_batch(batch):
                if record.seq != expected:
                    raise JournalError(
                        f"{path.name}: expected record {expected}, found {record.seq}"
                    )
                expected += 1
                yield record


def recover(directory: Path) -> dict[str, int]:
    """Compact segments left behind by a crash. Damaged originals are kept."""
    recovered: dict[str, int] = {}
    for path in sorted(directory.glob("[0-9]*.arrows")):
        if path.with_suffix(".parquet").exists():
            path.unlink()  # the crash fell between verification and cleanup
            continue
        batches, clean = _read_stream(path)
        if batches:
            _compact(path, batches)
        if clean:
            path.unlink()
        else:
            path.rename(path.with_suffix(".damaged"))
        recovered[path.stem] = sum(b.num_rows for b in batches)
    meta_path = directory / "session.json"
    if meta_path.exists():
        meta = json.loads(meta_path.read_text())
        if meta.get("status") == "recording":
            write_json_atomic(meta_path, meta | {"status": "recovered"})
    return recovered
