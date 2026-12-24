from __future__ import annotations

from typing import Any

import pytest
from obl_ingestion.capture import streams_joined
from obl_ingestion.records import Kind

FIRST = {Kind.DEPTH: 100, Kind.TRADE: 50, Kind.BOOK_TICKER: 98}
REACHED = {"last_depth_id": 99, "last_trade_id": 49, "last_quote_id": 98, "quiet": False}


def joined(first: dict[Kind, int] = FIRST, **changes: Any) -> bool:
    return streams_joined(first, **(REACHED | changes))


def without(kind: Kind) -> dict[Kind, int]:
    return {k: v for k, v in FIRST.items() if k is not kind}


def test_joins_exactly_when_every_stream_is_contiguous() -> None:
    assert joined()


@pytest.mark.parametrize(
    "behind", [{"last_depth_id": 98}, {"last_trade_id": 48}, {"last_quote_id": 97}]
)
def test_waits_while_any_one_stream_is_behind(behind: dict[str, int]) -> None:
    assert not joined(**behind)
    assert not joined(**behind, quiet=True)  # waiting longer does not excuse a known gap


@pytest.mark.parametrize("kind", [Kind.TRADE, Kind.BOOK_TICKER])
def test_a_silent_stream_needs_a_longer_overlap(kind: Kind) -> None:
    assert not joined(without(kind))
    assert joined(without(kind), quiet=True)


def test_depth_is_always_required() -> None:
    assert not joined(without(Kind.DEPTH), quiet=True)
    assert not joined(last_depth_id=None, quiet=True)


def test_the_first_trade_ever_seen() -> None:
    assert not joined(last_trade_id=None)
    assert joined(last_trade_id=None, quiet=True)
