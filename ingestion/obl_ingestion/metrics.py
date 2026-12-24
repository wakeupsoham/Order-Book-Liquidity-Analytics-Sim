"""Bounded latency samples."""

from __future__ import annotations

from collections import deque


class LatencyWindow:
    """Percentiles over the most recent samples, plus the all-time maximum."""

    def __init__(self, size: int = 20_000) -> None:
        self._samples: deque[int] = deque(maxlen=size)
        self.count = 0
        self.max = 0

    def add(self, value: int) -> None:
        self._samples.append(value)
        self.max = value if self.count == 0 else max(self.max, value)
        self.count += 1

    def summary(self, divisor: float = 1.0) -> dict[str, float] | None:
        if not self._samples:
            return None
        ordered = sorted(self._samples)

        def pick(q: float) -> float:
            return round(ordered[min(len(ordered) - 1, int(q * len(ordered)))] / divisor, 3)

        return {
            "count": self.count,
            "p50": pick(0.50),
            "p95": pick(0.95),
            "p99": pick(0.99),
            "max": round(self.max / divisor, 3),
        }
