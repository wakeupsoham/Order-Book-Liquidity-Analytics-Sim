/** What part of time and price is shown. Pure functions, so they can be tested. */

export interface View {
  spanMs: number;
  /** Right edge, or null to follow the present. */
  end: number | null;
  /** Distance shown on each side of the centre, in basis points of it. */
  halfBps: number;
  /** Price at the middle, or null to follow the market. */
  centre: number | null;
}

export interface Range {
  t0: number;
  t1: number;
  p0: number;
  p1: number;
}

export const MIN_SPAN_MS = 10_000;
export const MIN_HALF_BPS = 0.2;
export const MAX_HALF_BPS = 200;
/** Share of the window left empty to the right of the present. */
export const FUTURE = 0.03;

const clamp = (x: number, low: number, high: number) => Math.min(high, Math.max(low, x));

/** Following the market, move only once the price nears the edge. A view that
 *  slides with every tick would be unreadable. */
export function followPrice(centre: number | null, mid: number, halfBps: number): number {
  if (centre === null) return mid;
  const distance = (Math.abs(mid - centre) / centre) * 1e4;
  return distance > halfBps / 2 ? mid : centre;
}

export function resolve(view: View, now: number, following: number): Range {
  const t1 = view.end ?? now + view.spanMs * FUTURE;
  const centre = view.centre ?? following;
  const half = (centre * view.halfBps) / 1e4;
  return { t0: t1 - view.spanMs, t1, p0: centre - half, p1: centre + half };
}

export function zoomTime(
  view: View,
  range: Range,
  factor: number,
  at: number,
  maxSpanMs: number,
): View {
  const spanMs = clamp(view.spanMs * factor, MIN_SPAN_MS, maxSpanMs);
  if (view.end === null) return { ...view, spanMs };
  // Whatever is under the pointer stays there.
  const share = (range.t1 - at) / view.spanMs;
  return { ...view, spanMs, end: at + share * spanMs };
}

export function zoomPrice(view: View, range: Range, factor: number, at: number): View {
  const halfBps = clamp(view.halfBps * factor, MIN_HALF_BPS, MAX_HALF_BPS);
  if (view.centre === null) return { ...view, halfBps };
  const share = (at - range.p0) / (range.p1 - range.p0); // 0 at the bottom, 1 at the top
  // centre·(1 + (2·share − 1)·half) = at
  const centre = at / (1 + ((2 * share - 1) * halfBps) / 1e4);
  return { ...view, halfBps, centre };
}

/** Move by a distance. Reaching the present again resumes following it. */
export function pan(
  view: View,
  range: Range,
  by: { ms?: number; price?: number },
  limits: { now: number; oldest: number },
): View {
  let next = view;
  if (by.ms) {
    const live = limits.now + view.spanMs * FUTURE;
    const oldest = Math.min(live, limits.oldest + view.spanMs * 0.1);
    const end = Math.max(range.t1 + by.ms, oldest);
    next = { ...next, end: end >= live ? null : end };
  }
  if (by.price) next = { ...next, centre: (range.p0 + range.p1) / 2 + by.price };
  return next;
}
