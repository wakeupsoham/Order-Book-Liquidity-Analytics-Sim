import { describe, expect, it } from "vitest";
import {
  followPrice,
  FUTURE,
  MAX_HALF_BPS,
  MIN_SPAN_MS,
  pan,
  resolve,
  type View,
  zoomPrice,
  zoomTime,
} from "./view.ts";

const NOW = 1_000_000;
const live: View = { spanMs: 60_000, end: null, halfBps: 10, centre: null };
const fixed: View = { spanMs: 60_000, end: 900_000, halfBps: 10, centre: 100 };
const range = (v: View) => resolve(v, NOW, 100);
const limits = { now: NOW, oldest: 0 };

describe("the visible range", () => {
  it("follows the present and the market until told otherwise", () => {
    const r = range(live);
    expect(r.t1).toBe(NOW + 60_000 * FUTURE);
    expect(r.t1 - r.t0).toBe(60_000);
    expect([r.p0, r.p1]).toEqual([99.9, 100.1]);
    expect(range(fixed).t1).toBe(900_000);
  });

  it("moves with the price only when it nears the edge", () => {
    expect(followPrice(null, 100, 10)).toBe(100);
    expect(followPrice(100, 100.04, 10)).toBe(100);
    expect(followPrice(100, 100.06, 10)).toBe(100.06);
  });

  it("zooms around the pointer", () => {
    const at = 870_000;
    const share = (v: View, t: number) => (t - range(v).t0) / (range(v).t1 - range(v).t0);
    const zoomed = zoomTime(fixed, range(fixed), 0.5, at, 900_000);
    expect(zoomed.spanMs).toBe(30_000);
    expect(share(zoomed, at)).toBeCloseTo(share(fixed, at));

    const p = 100.07;
    const height = (v: View) => (p - range(v).p0) / (range(v).p1 - range(v).p0);
    const closer = zoomPrice(fixed, range(fixed), 0.4, p);
    expect(closer.halfBps).toBe(4);
    expect(height(closer)).toBeCloseTo(height(fixed));
  });

  it("stays live while zooming, and within limits", () => {
    expect(zoomTime(live, range(live), 0.5, 0, 900_000).end).toBeNull();
    expect(zoomTime(live, range(live), 1e-9, 0, 900_000).spanMs).toBe(MIN_SPAN_MS);
    expect(zoomTime(live, range(live), 1e9, 0, 900_000).spanMs).toBe(900_000);
    expect(zoomPrice(live, range(live), 1e9, 100)).toMatchObject({
      halfBps: MAX_HALF_BPS,
      centre: null,
    });
  });

  it("leaves the present when moved, and returns on reaching it", () => {
    const back = pan(live, range(live), { ms: -20_000 }, limits);
    expect(back.end).toBe(range(live).t1 - 20_000);
    expect(back.centre).toBeNull(); // still follows the price
    expect(pan(back, range(back), { ms: 25_000 }, limits).end).toBeNull();
    const oldest = pan(back, range(back), { ms: -1e12 }, limits);
    expect(range(oldest).t0).toBeLessThan(0);
    expect(range(oldest).t1).toBeGreaterThan(0); // some history is still visible
    expect(pan(live, range(live), { price: 0.05 }, limits).centre).toBeCloseTo(100.05);
  });
});
