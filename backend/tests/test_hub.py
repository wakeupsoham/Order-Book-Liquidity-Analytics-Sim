from __future__ import annotations

import asyncio
import json

import pytest
from obl_backend.hub import Hub, HubFull


async def texts(box, count: int) -> list[str]:
    return [(await asyncio.wait_for(box.get(), 1))[0] for _ in range(count)]


async def test_a_replaceable_channel_keeps_only_the_newest() -> None:
    hub = Hub(10)
    slow, fast = hub.subscribe("orderbook", "A"), hub.subscribe("orderbook", "A")
    got = []
    for i in range(5):
        hub.publish("orderbook", "A", str(i))
        got += await texts(fast, 1)
    assert got == ["0", "1", "2", "3", "4"]
    assert await texts(slow, 1) == ["4"]
    assert hub.dropped == 4
    with pytest.raises(TimeoutError):
        await asyncio.wait_for(slow.get(), 0.01)


async def test_a_queue_reports_exactly_what_it_lost() -> None:
    hub = Hub(10)
    box = hub.subscribe("trades", "A")
    for i in range(57):
        hub.publish("trades", "A", str(i))
    first, *rest = await texts(box, 51)
    assert json.loads(first) == {"type": "gap", "missed_messages": 7}
    assert rest == [str(i) for i in range(7, 57)]
    assert hub.dropped == 7
    hub.publish("trades", "A", "next")
    assert await texts(box, 1) == ["next"]  # the gap is reported once


async def test_messages_go_only_to_their_channel_and_symbol() -> None:
    hub = Hub(10)
    a, b = hub.subscribe("trades", "A"), hub.subscribe("trades", "B")
    other = hub.subscribe("orderbook", "A")
    hub.publish("trades", "A", "for a")
    assert await texts(a, 1) == ["for a"]
    for box in (b, other):
        with pytest.raises(TimeoutError):
            await asyncio.wait_for(box.get(), 0.01)


def test_the_client_limit_covers_all_channels_and_is_released() -> None:
    hub = Hub(2)
    box = hub.subscribe("trades", "A")
    hub.subscribe("heatmap", "B")
    with pytest.raises(HubFull):
        hub.subscribe("orderbook", "A")
    assert hub.wanted("trades", "A") and hub.counts("A") == {"trades": 1}
    hub.unsubscribe("trades", "A", box)
    assert not hub.wanted("trades", "A") and hub.counts("A") == {}
    hub.subscribe("orderbook", "A")
