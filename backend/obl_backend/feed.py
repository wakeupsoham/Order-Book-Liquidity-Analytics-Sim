"""Turns one symbol's live engine into messages, and remembers recent history.

Called by the capture after every input, on the event loop. Timer ticks (every
100 ms) set the pace, so a burst of market data does not cause a burst of
messages. All history is bounded.
"""

from __future__ import annotations

import json
import time
from collections import deque
from itertools import islice
from typing import Any

from obl_ingestion.analysis import readable
from obl_ingestion.capture import SymbolCapture
from obl_ingestion.driver import EngineDriver
from obl_ingestion.metrics import LatencyWindow
from obl_ingestion.records import Kind, Record
from obl_ingestion.replay import heatmap_config
from obl_ingestion.settings import Settings

from .heatmap import EncodedColumn, encode
from .hub import Channel, Hub, Message

_TICK_MS = 100
_TICKS_PER_S = 10
BOOK_LEVELS = 20
_RECENT_TRADES = 10_000
_RECENT_EVENTS = 20_000
_FIRST_MESSAGE_ITEMS = 100


def newest(items: deque[Any], limit: int) -> list[Any]:
    """The last `limit` items, oldest first, without copying the rest."""
    out = list(islice(reversed(items), limit))
    out.reverse()
    return out


def _dump(message: dict[str, Any]) -> str:
    return json.dumps(message, separators=(",", ":"), allow_nan=False)


class SymbolFeed:
    def __init__(
        self, capture: SymbolCapture, session_id: str, hub: Hub, settings: Settings
    ) -> None:
        self.capture = capture
        self.session_id = session_id
        self.symbol = capture.instrument.symbol
        self.trades: deque[dict[str, Any]] = deque(maxlen=_RECENT_TRADES)
        self.events: deque[dict[str, Any]] = deque(maxlen=_RECENT_EVENTS)
        self.history: deque[dict[str, Any]] = deque(maxlen=settings.history_s)
        column_ms = heatmap_config(settings.heatmap).column_ms
        self.columns: deque[EncodedColumn] = deque(
            maxlen=max(1, settings.heatmap_history_s * 1000 // column_ms)
        )
        self.publish_ns = LatencyWindow(5_000)

        self._engine = capture.driver.engine
        self._decimals = capture.instrument.price_decimals, capture.instrument.qty_decimals
        self._hub = hub
        self._book_ticks = settings.book_interval_ms // _TICK_MS
        self._analytics_ticks = settings.analytics_interval_ms // _TICK_MS
        self._ticks = 0
        self._new_trades: list[dict[str, Any]] = []
        self._next_event_id = 0
        self._last_depth_ns: int | None = None
        self._last_exchange_us: int | None = None

    # --- Input -------------------------------------------------------------

    def observe(self, record: Record, _: EngineDriver) -> None:
        match record.kind:
            case Kind.TICK:
                self._on_tick(record)
            case Kind.DEPTH:
                self._last_depth_ns = record.recv_mono_ns
                self._last_exchange_us = record.exchange_ts_us
            case Kind.TRADE:
                price, qty = self._decimals
                assert record.price is not None and record.qty is not None
                self._new_trades.append(
                    {
                        "id": record.trade_id,
                        "ts_us": record.trade_ts_us,
                        "price": record.price / 10**price,
                        "qty": record.qty / 10**qty,
                        "side": "sell" if record.buyer_is_maker else "buy",
                    }
                )
            case _:
                pass

    def _on_tick(self, record: Record) -> None:
        started = time.monotonic_ns()
        self._ticks += 1
        self._publish_trades()
        self._publish_events()
        self._publish_columns(record.recv_wall_us * 1000 - record.recv_mono_ns)
        if self._ticks % self._book_ticks == 0 and self._hub.wanted("orderbook", self.symbol):
            self._publish("orderbook", self.orderbook(BOOK_LEVELS))
        if self._ticks % self._analytics_ticks == 0 and self._hub.wanted("analytics", self.symbol):
            self._publish("analytics", self.analytics())
        if self._ticks % _TICKS_PER_S == 0:
            self.history.append(self._history_point(record.recv_wall_us))
            # These channels can be quiet; without this, silence would be ambiguous.
            heartbeat = _dump({"type": "heartbeat", **self.status()})
            for channel in ("trades", "liquidity-events", "heatmap"):
                self._hub.publish(channel, self.symbol, heartbeat)
        self.publish_ns.add(time.monotonic_ns() - started)

    # --- Messages ----------------------------------------------------------

    def status(self) -> dict[str, Any]:
        age = None
        if self._last_depth_ns is not None:
            age = round((time.monotonic_ns() - self._last_depth_ns) / 1e6, 1)
        return {
            "symbol": self.symbol,
            "state": self._engine.state,
            "valid": self._engine.valid,
            "data_age_ms": age,
            "exchange_ts_us": self._last_exchange_us,
            "server_ts_us": time.time_ns() // 1000,
        }

    def orderbook(self, levels: int) -> dict[str, Any]:
        view = self._engine.view(levels)
        out = {"type": "orderbook", **self.status(), "last_update_id": None, "bids": [], "asks": []}
        if view is None or not view.valid:
            return out  # a stale book is not sent, so it cannot be shown as live
        price, qty = (10**d for d in self._decimals)
        out["last_update_id"] = view.last_update_id
        for name, side in (("bids", view.bids), ("asks", view.asks)):
            out[name] = [[p / price, q / qty] for p, q in zip(side.prices, side.qtys, strict=True)]
        return out

    def analytics(self) -> dict[str, Any]:
        metrics = readable(self._engine.metrics(), *self._decimals)
        return {"type": "analytics", **self.status(), "metrics": metrics}

    def first_message(self, channel: Channel) -> Message | None:
        """What a new subscriber needs before live messages. The heat map has none:
        clients fetch its history over HTTP."""
        match channel:
            case "orderbook":
                return _dump(self.orderbook(BOOK_LEVELS))
            case "analytics":
                return _dump(self.analytics())
            case "trades":
                # Those of the unfinished tick follow in the next message.
                return self._batch("trades", newest(self.trades, _FIRST_MESSAGE_ITEMS), True)
            case "liquidity-events":
                return self._batch(
                    "liquidity_events", newest(self.events, _FIRST_MESSAGE_ITEMS), True
                )
            case "heatmap":
                return None

    def _batch(self, kind: str, items: list[dict[str, Any]], snapshot: bool = False) -> str:
        key = "trades" if kind == "trades" else "events"
        return _dump({"type": kind, **self.status(), "snapshot": snapshot, key: items})

    def _publish(self, channel: Channel, message: dict[str, Any]) -> None:
        self._hub.publish(channel, self.symbol, _dump(message))

    def _publish_trades(self) -> None:
        if not self._new_trades:
            return
        batch, self._new_trades = self._new_trades, []
        self.trades.extend(batch)
        if self._hub.wanted("trades", self.symbol):
            self._hub.publish("trades", self.symbol, self._batch("trades", batch))

    def _publish_events(self) -> None:
        batch = []
        for event in self.capture.new_events:
            batch.append({"id": self._next_event_id, **readable(dict(event), *self._decimals)})
            self._next_event_id += 1
        self.events.extend(batch)
        if batch and self._hub.wanted("liquidity-events", self.symbol):
            self._hub.publish(
                "liquidity-events", self.symbol, self._batch("liquidity_events", batch)
            )

    def _publish_columns(self, wall_offset_ns: int) -> None:
        for column in self._engine.take_heatmap_columns():
            encoded = encode(column, *self._decimals, wall_offset_ns)
            self.columns.append(encoded)
            self._hub.publish("heatmap", self.symbol, encoded.data)

    def _history_point(self, wall_us: int) -> dict[str, Any]:
        metrics = readable(self._engine.metrics(), *self._decimals)
        book = metrics["book"] or {}
        window = min(metrics["windows"], key=lambda w: w["window_s"])
        names = ("mid", "spread_bps", "microprice", "imbalance", "weighted_imbalance")
        flow = ("realized_vol_bps", "buy_qty", "sell_qty", "ofi", "ofi_normalized")
        return {
            "ts_us": wall_us,
            "state": self._engine.state,
            **{name: book.get(name) for name in names},
            **{name: window[name] for name in flow},
        }

    def heatmap(self, after_index: int | None, limit: int) -> list[bytes]:
        """The newest encoded columns, oldest first."""
        columns = newest(self.columns, limit)
        return [c.data for c in columns if after_index is None or c.index > after_index]
