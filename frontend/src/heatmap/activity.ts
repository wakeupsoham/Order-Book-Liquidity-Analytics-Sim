/** Trades and events, arranged for drawing. */

import type { LiquidityEvent, Trade, Wall } from "../types/api.ts";

export interface TradeGroup {
  /** Middle of the period, milliseconds since 1970. */
  time: number;
  side: "buy" | "sell";
  qty: number;
  /** Average price, weighted by quantity. */
  price: number;
}

/** First index whose item is not before `time`, in items sorted by time. */
export function lowerBound<T>(
  items: readonly T[],
  time: number,
  timeOf: (item: T) => number,
): number {
  let low = 0;
  let high = items.length;
  while (low < high) {
    const middle = (low + high) >> 1;
    if (timeOf(items[middle]!) < time) low = middle + 1;
    else high = middle;
  }
  return low;
}

/** Total the trades of each period by aggressor. Periods start at multiples of
 *  `periodMs`, so groups do not change as the view moves. */
export function groupTrades(
  trades: readonly Trade[],
  t0: number,
  t1: number,
  periodMs: number,
): TradeGroup[] {
  const from = Math.floor(t0 / periodMs) * periodMs;
  const groups = new Map<string, TradeGroup>();
  for (let i = lowerBound(trades, from * 1e3, (t) => t.ts_us); i < trades.length; i++) {
    const trade = trades[i]!;
    const ms = trade.ts_us / 1e3;
    if (ms >= t1) break;
    const period = Math.floor(ms / periodMs);
    const key = `${period}${trade.side}`;
    const group = groups.get(key);
    if (group) {
      group.price += ((trade.price - group.price) * trade.qty) / (group.qty + trade.qty);
      group.qty += trade.qty;
    } else {
      const time = (period + 0.5) * periodMs;
      groups.set(key, { time, side: trade.side, qty: trade.qty, price: trade.price });
    }
  }
  return [...groups.values()];
}

export interface WallSpan {
  side: "bid" | "ask";
  price: number;
  from: number;
  /** Null while the wall still stands. */
  to: number | null;
  peak: number;
}

/** Walls that ended, from their events, and those still standing. */
export function wallSpans(
  events: readonly LiquidityEvent[],
  open: readonly Wall[],
  bucket: number,
): WallSpan[] {
  const spans: WallSpan[] = [];
  for (const e of events) {
    if (e.type !== "WALL_ENDED" || e.bucket_ticks !== bucket) continue;
    spans.push({
      side: e.side,
      price: e.price,
      from: (e.at_us - e.duration_us) / 1e3,
      to: e.at_us / 1e3,
      peak: e.qty,
    });
  }
  for (const w of open) {
    if (w.bucket_ticks !== bucket) continue;
    spans.push({
      side: w.side,
      price: w.price,
      from: w.opened_us / 1e3,
      to: null,
      peak: w.peak_qty,
    });
  }
  return spans;
}
