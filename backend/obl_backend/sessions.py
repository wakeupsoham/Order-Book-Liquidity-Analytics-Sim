"""Reads recorded sessions from disk. Blocking: call it in a thread."""

from __future__ import annotations

import re
from pathlib import Path
from typing import Any

from obl_ingestion.journal import JournalError
from obl_ingestion.replay import load_metadata

SESSION_ID = r"^\d{8}T\d{6}Z-[a-z]{1,20}-[A-Z0-9]{2,20}-[0-9a-f]{6}$"


def _summary(directory: Path, meta: dict[str, Any]) -> dict[str, Any]:
    names = ("session_id", "status", "venue", "symbol", "started_at", "ended_at")
    try:
        out = {name: meta[name] for name in names}
    except KeyError as exc:
        raise JournalError(f"session.json has no {exc}") from exc
    out["records"] = (meta.get("summary") or {}).get("records")
    out["size_bytes"] = 0
    for path in directory.iterdir():
        try:
            out["size_bytes"] += path.stat().st_size
        except FileNotFoundError:
            continue  # a segment was being compacted just now
    return out


def list_sessions(data_dir: Path, limit: int) -> dict[str, Any]:
    """The newest sessions first."""
    sessions: list[dict[str, Any]] = []
    unreadable = 0
    names = [p.name for p in data_dir.iterdir()] if data_dir.is_dir() else []
    for name in sorted((n for n in names if re.match(SESSION_ID, n)), reverse=True):
        if len(sessions) >= limit:
            break
        try:
            sessions.append(_summary(data_dir / name, load_metadata(data_dir / name)))
        except JournalError:
            unreadable += 1
    return {"sessions": sessions, "unreadable": unreadable}


def read_session(data_dir: Path, session_id: str) -> dict[str, Any] | None:
    """None if there is no such session. Raises JournalError if it is damaged."""
    if not re.match(SESSION_ID, session_id):
        return None  # also keeps the path inside data_dir
    directory = data_dir / session_id
    if not directory.is_dir():
        return None
    meta = load_metadata(directory)
    return {**_summary(directory, meta), "metadata": meta}
