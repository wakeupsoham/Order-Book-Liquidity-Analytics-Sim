"""Per-symbol scales, taken from the exchange rather than assumed."""

from __future__ import annotations

from dataclasses import dataclass


@dataclass(slots=True, frozen=True)
class Instrument:
    venue: str
    symbol: str
    price_decimals: int
    qty_decimals: int
