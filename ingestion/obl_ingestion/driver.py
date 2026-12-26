"""Feeds records to the engine. The only place where records become calls."""

from __future__ import annotations

from obl_engine import AnalyticsConfig, HeatmapConfig, Step, SymbolEngine, SyncConfig

from .records import Kind, Record


class EngineDriver:
    def __init__(
        self,
        sync: SyncConfig | None = None,
        analytics: AnalyticsConfig | None = None,
        heatmap: HeatmapConfig | None = None,
    ) -> None:
        self.engine = SymbolEngine(sync or SyncConfig(), analytics or AnalyticsConfig(), heatmap)

    def apply(self, r: Record) -> Step | None:
        """Apply one record. Returns None for kinds that cannot change the sync state."""
        now = r.recv_mono_ns
        match r.kind:
            case Kind.DEPTH:
                assert r.first_id is not None and r.last_id is not None
                assert r.bids is not None and r.asks is not None
                return self.engine.on_depth(
                    r.first_id, r.last_id, r.exchange_ts_us, r.bids, r.asks, now
                )
            case Kind.TICK:
                return self.engine.on_tick(now)
            case Kind.SNAPSHOT:
                assert r.request_id is not None and r.last_id is not None
                assert r.bids is not None and r.asks is not None and r.snapshot_limit is not None
                return self.engine.on_snapshot(
                    r.request_id, r.last_id, r.snapshot_limit, r.bids, r.asks, now
                )
            case Kind.SNAPSHOT_FAILED:
                assert r.request_id is not None
                return self.engine.on_snapshot_failed(r.request_id, now)
            case Kind.DEPTH_REJECTED:
                return self.engine.on_depth_rejected(now)
            case Kind.CONNECTED:
                assert r.conn_id is not None
                return self.engine.on_connected(r.conn_id, now)
            case Kind.DISCONNECTED:
                assert r.conn_id is not None
                return self.engine.on_disconnected(r.conn_id, now)
            case Kind.START:
                return self.engine.start(now)
            case Kind.TRADE:
                assert r.price is not None and r.qty is not None
                assert r.trade_ts_us is not None and r.buyer_is_maker is not None
                self.engine.on_trade(r.price, r.qty, r.trade_ts_us, r.buyer_is_maker, now)
                return None
            case Kind.BOOK_TICKER:
                assert r.bids is not None and r.asks is not None
                self.engine.on_quote(r.bids, r.asks, now)
                return None
            case Kind.REJECTED | Kind.HANDOVER | Kind.CHECKPOINT:
                return None
