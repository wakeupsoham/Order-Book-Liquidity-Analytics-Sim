"""The normalized record: one row per engine input, in the order it was applied.

Live capture and replay share this type and `EngineDriver.apply`, so a replayed
session runs exactly the code that ran live.
"""

from __future__ import annotations

from dataclasses import dataclass
from enum import StrEnum

from obl_engine import Levels

SCHEMA_VERSION = 2
"""2 added `analytics_digest`. Version 1 recordings are still readable."""


class Kind(StrEnum):
    # Engine inputs. Replay feeds these back in sequence order.
    START = "start"
    CONNECTED = "connected"
    DISCONNECTED = "disconnected"
    DEPTH = "depth"
    DEPTH_REJECTED = "depth_rejected"
    SNAPSHOT = "snapshot"
    SNAPSHOT_FAILED = "snapshot_failed"
    TICK = "tick"
    TRADE = "trade"
    BOOK_TICKER = "book_ticker"
    # Notes: context and self-checks, never inputs.
    REJECTED = "rejected"
    HANDOVER = "handover"
    CHECKPOINT = "checkpoint"


@dataclass(slots=True, frozen=True, kw_only=True)
class Record:
    kind: Kind
    recv_wall_us: int
    """Wall clock at receipt. Comparable with exchange time, minus clock offset."""
    recv_mono_ns: int
    """Monotonic clock at receipt. The only clock the engine sees."""
    seq: int = -1
    """Position in the session; assigned when the record is applied."""
    exchange_ts_us: int | None = None
    conn_id: int | None = None
    request_id: int | None = None

    first_id: int | None = None
    """DEPTH: first update ID (U). TRADE: first individual trade ID."""
    last_id: int | None = None
    """DEPTH: final update ID (u). SNAPSHOT, BOOK_TICKER, CHECKPOINT: the update
    ID. TRADE: last individual trade ID."""
    bids: Levels | None = None
    asks: Levels | None = None
    """BOOK_TICKER uses one-level sides, or empty if that side has no quote."""
    snapshot_limit: int | None = None

    trade_id: int | None = None
    price: int | None = None
    qty: int | None = None
    trade_ts_us: int | None = None
    buyer_is_maker: bool | None = None
    """True means the seller was the aggressor."""

    state: str | None = None
    digest: int | None = None
    """CHECKPOINT: the engine's state and book hash after the previous record."""
    analytics_digest: int | None = None
    """CHECKPOINT: hash of all liquidity events and flow totals so far."""
    detail: str | None = None
