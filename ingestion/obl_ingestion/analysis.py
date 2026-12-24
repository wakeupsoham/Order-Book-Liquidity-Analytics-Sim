"""Replays a session and writes its metrics and liquidity events as JSON lines."""

from __future__ import annotations

import json
from pathlib import Path
from typing import TYPE_CHECKING, Any, TextIO

from .driver import EngineDriver
from .records import Kind, Record
from .replay import load_metadata, verify_session

if TYPE_CHECKING:
    from obl_engine import LiquidityEvent

_PRICES = {"mid", "spread", "microprice", "microprice_minus_mid", "price", "to_price"}
_PRICES |= {"largest_price"}
_QUANTITIES = {"qty", "ofi"}


def readable(value: Any, price_decimals: int, qty_decimals: int) -> Any:
    """Convert ticks and lots, recognized by field name, to ordinary units. For
    display and export only: the engine's integers are the exact values."""
    if isinstance(value, list):
        return [readable(v, price_decimals, qty_decimals) for v in value]
    if not isinstance(value, dict):
        return value
    out: dict[str, Any] = {}
    for key, v in value.items():
        if key in _PRICES and v is not None:
            out[key] = v / 10**price_decimals
        elif (key in _QUANTITIES or key.endswith("_qty")) and v is not None:
            out[key] = v / 10**qty_decimals
        else:
            out[key] = readable(v, price_decimals, qty_decimals)
    return out


def analyze_session(
    directory: Path, output: Path, every_s: float, overrides: dict[str, Any] | None = None
) -> dict[str, Any]:
    """Write metrics.jsonl and events.jsonl to `output`; return the replay report."""
    meta = load_metadata(directory)
    decimals = meta["price_decimals"], meta["qty_decimals"]
    period_ns = int(every_s * 1e9)
    next_at: int | None = None

    def write(file: TextIO, value: dict[str, Any]) -> None:
        file.write(json.dumps(readable(value, *decimals)) + "\n")

    output.mkdir(parents=True, exist_ok=True)
    with (output / "metrics.jsonl").open("w") as metrics, (output / "events.jsonl").open("w") as ev:

        def observe(record: Record, driver: EngineDriver, found: list[LiquidityEvent]) -> None:
            nonlocal next_at
            for event in found:
                write(ev, dict(event))
            if record.kind is Kind.TICK and (next_at is None or record.recv_mono_ns >= next_at):
                next_at = record.recv_mono_ns + period_ns
                row = {"recv_wall_us": record.recv_wall_us, "state": driver.engine.state}
                write(metrics, row | driver.engine.metrics())

        return verify_session(directory, observe, overrides).to_dict()
