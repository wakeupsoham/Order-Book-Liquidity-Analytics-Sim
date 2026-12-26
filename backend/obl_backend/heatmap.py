"""Binary format of heat map columns. Described in docs/API.md.

A column is a 72-byte little-endian header followed by float32 rows. Its length is
always a multiple of 8, so columns can be concatenated and read in place.
"""

from __future__ import annotations

import struct
from dataclasses import dataclass

from obl_engine import HeatmapColumn

FORMAT_VERSION = 1
_HEADER = struct.Struct("<HHHHIIddddddd")


@dataclass(slots=True, frozen=True)
class EncodedColumn:
    index: int
    data: bytes


def encode(
    column: HeatmapColumn, price_decimals: int, qty_decimals: int, wall_offset_ns: int
) -> EncodedColumn:
    """`wall_offset_ns` is wall time minus monotonic time."""
    tick = 10**price_decimals
    cells = column.cells(10**-qty_decimals)
    header = _HEADER.pack(
        FORMAT_VERSION,
        column.bid_rows,
        column.ask_rows,
        0,
        column.index,
        _HEADER.size + len(cells),
        (column.start_ns + wall_offset_ns) / 1e6,
        (column.end_ns + wall_offset_ns) / 1e6,
        column.bin_ticks / tick,
        column.bid_first_bin * column.bin_ticks / tick,
        column.ask_first_bin * column.bin_ticks / tick,
        column.best_bid / tick,
        column.best_ask / tick,
    )
    return EncodedColumn(column.index, header + cells)
