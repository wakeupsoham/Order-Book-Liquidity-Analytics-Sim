"""Feeds records to the engine. The only place where records become calls."""

from __future__ import annotations

from obl_engine import Step, SyncConfig, Synchronizer

from .records import Kind, Record


class EngineDriver:
    def __init__(self, config: SyncConfig | None = None) -> None:
        self.sync = Synchronizer(config or SyncConfig())

    def apply(self, r: Record) -> Step | None:
        """Apply one record. Returns None for kinds the engine does not consume."""
        now = r.recv_mono_ns
        match r.kind:
            case Kind.DEPTH:
                assert r.first_id is not None and r.last_id is not None
                assert r.bids is not None and r.asks is not None
                return self.sync.on_depth(
                    r.first_id, r.last_id, r.exchange_ts_us, r.bids, r.asks, now
                )
            case Kind.TICK:
                return self.sync.on_tick(now)
            case Kind.SNAPSHOT:
                assert r.request_id is not None and r.last_id is not None
                assert r.bids is not None and r.asks is not None and r.snapshot_limit is not None
                return self.sync.on_snapshot(
                    r.request_id, r.last_id, r.snapshot_limit, r.bids, r.asks, now
                )
            case Kind.SNAPSHOT_FAILED:
                assert r.request_id is not None
                return self.sync.on_snapshot_failed(r.request_id, now)
            case Kind.DEPTH_REJECTED:
                return self.sync.on_depth_rejected(now)
            case Kind.CONNECTED:
                assert r.conn_id is not None
                return self.sync.on_connected(r.conn_id, now)
            case Kind.DISCONNECTED:
                assert r.conn_id is not None
                return self.sync.on_disconnected(r.conn_id, now)
            case Kind.START:
                return self.sync.start(now)
            case Kind.TRADE | Kind.BOOK_TICKER | Kind.REJECTED | Kind.HANDOVER | Kind.CHECKPOINT:
                return None
