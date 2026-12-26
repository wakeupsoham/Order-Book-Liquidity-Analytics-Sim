"""Fan-out of messages to clients, each at its own speed.

Every client has a mailbox. Publishing never waits: a slow client loses messages
from its own mailbox, in a way its channel can tolerate, and affects nobody else.
Everything runs on the event loop, so no locks are needed.
"""

from __future__ import annotations

import asyncio
import json
import time
from collections import deque
from typing import Literal, Protocol

from obl_ingestion.metrics import LatencyWindow

Channel = Literal["orderbook", "analytics", "trades", "liquidity-events", "heatmap"]
Message = str | bytes


class Mailbox(Protocol):
    def put(self, message: Message) -> None: ...

    async def get(self) -> tuple[Message, int]:
        """The next message and when it was published, on the monotonic clock."""


class LatestMailbox:
    """Keeps only the newest message. For channels where each message replaces
    the one before it."""

    def __init__(self, on_drop: _DropCounter) -> None:
        self._item: tuple[Message, int] | None = None
        self._ready = asyncio.Event()
        self._on_drop = on_drop

    def put(self, message: Message) -> None:
        if self._item is not None:
            self._on_drop.count += 1
        self._item = (message, time.monotonic_ns())
        self._ready.set()

    async def get(self) -> tuple[Message, int]:
        await self._ready.wait()
        assert self._item is not None
        item, self._item = self._item, None
        self._ready.clear()
        return item


class QueueMailbox:
    """Keeps a bounded backlog. When it overflows the oldest messages go, and the
    client is told how many before it receives anything newer."""

    def __init__(self, limit: int, on_drop: _DropCounter) -> None:
        self._items: deque[tuple[Message, int]] = deque()
        self._limit = limit
        self._missing = 0
        self._ready = asyncio.Event()
        self._on_drop = on_drop

    def put(self, message: Message) -> None:
        if len(self._items) >= self._limit:
            self._items.popleft()
            self._missing += 1
            self._on_drop.count += 1
        self._items.append((message, time.monotonic_ns()))
        self._ready.set()

    async def get(self) -> tuple[Message, int]:
        await self._ready.wait()
        if self._missing:
            gap = json.dumps({"type": "gap", "missed_messages": self._missing})
            self._missing = 0
            return gap, time.monotonic_ns()
        item = self._items.popleft()
        if not self._items:
            self._ready.clear()
        return item


class _DropCounter:
    def __init__(self) -> None:
        self.count = 0


_BACKLOG: dict[Channel, int] = {"trades": 50, "liquidity-events": 50, "heatmap": 40}
"""Messages kept per client. Channels not listed keep only the latest."""


class HubFull(Exception):
    pass


class Hub:
    def __init__(self, max_clients: int) -> None:
        self._max_clients = max_clients
        self._mailboxes: dict[tuple[Channel, str], set[Mailbox]] = {}
        self._dropped = _DropCounter()
        self.clients = 0
        self.delivery_ns = LatencyWindow(5_000)
        """From publishing a message to handing it to the operating system."""

    @property
    def dropped(self) -> int:
        return self._dropped.count

    def subscribe(self, channel: Channel, symbol: str) -> Mailbox:
        if self.clients >= self._max_clients:
            raise HubFull
        limit = _BACKLOG.get(channel)
        box: Mailbox = (
            LatestMailbox(self._dropped) if limit is None else QueueMailbox(limit, self._dropped)
        )
        self._mailboxes.setdefault((channel, symbol), set()).add(box)
        self.clients += 1
        return box

    def unsubscribe(self, channel: Channel, symbol: str, box: Mailbox) -> None:
        self._mailboxes[channel, symbol].remove(box)
        self.clients -= 1

    def wanted(self, channel: Channel, symbol: str) -> bool:
        return bool(self._mailboxes.get((channel, symbol)))

    def publish(self, channel: Channel, symbol: str, message: Message) -> None:
        for box in self._mailboxes.get((channel, symbol), ()):
            box.put(message)

    def counts(self, symbol: str) -> dict[str, int]:
        return {c: len(boxes) for (c, s), boxes in self._mailboxes.items() if s == symbol and boxes}
