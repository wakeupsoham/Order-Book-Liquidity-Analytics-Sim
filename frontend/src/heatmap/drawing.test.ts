/** Colours, axes, and how trades and events are arranged. */

import { describe, expect, it } from "vitest";
import type { LiquidityEvent, Trade, Wall } from "../types/api.ts";
import { groupTrades, wallSpans } from "./activity.ts";
import { priceStep, ticks, timeStep } from "./axis.ts";
import { colorTable, type Curve, intensity, lightness, niceCeil } from "./colors.ts";

describe("colours", () => {
  it("get lighter with every step, so more always looks like more", () => {
    for (const palette of ["sides", "thermal"] as const) {
      const table = colorTable(palette);
      for (const row of [0, 1]) {
        const steps = Array.from({ length: 256 }, (_, i) => {
          const at = 4 * (row * 256 + i);
          return lightness([table[at]!, table[at + 1]!, table[at + 2]!]);
        });
        expect(steps[255]! - steps[0]!).toBeGreaterThan(0.7);
        // Eight-bit colours cannot rise at every single step, but must never fall.
        for (let i = 4; i < 256; i += 4) expect(steps[i]!).toBeGreaterThan(steps[i - 4]!);
      }
    }
  });

  it("map quantity to intensity in order, from 0 to 1", () => {
    for (const curve of ["linear", "sqrt", "log"] satisfies Curve[]) {
      expect(intensity(0, 10, curve)).toBe(0);
      expect(intensity(10, 10, curve)).toBeCloseTo(1);
      expect(intensity(99, 10, curve)).toBeCloseTo(1);
      expect(intensity(3, 10, curve)).toBeGreaterThan(intensity(2, 10, curve));
      expect(intensity(3, 0, curve)).toBe(0);
    }
  });

  it("round the top of the scale upwards", () => {
    expect([0.01234, 9.99, 10, 123, 0].map(niceCeil).map((v) => Number(v.toPrecision(6)))).toEqual([
      0.013, 10, 10, 130, 0,
    ]);
  });
});

describe("axes", () => {
  it("use round steps no finer than one tick", () => {
    expect(priceStep(97, 10, 0.01)).toBe(10);
    expect(priceStep(48, 10, 0.01)).toBe(5);
    expect(priceStep(0.03, 10, 0.01)).toBeCloseTo(0.01);
    expect(timeStep(300_000, 10)).toBe(30_000);
    expect(ticks(9.5, 30.2, 10)).toEqual([10, 20, 30]);
  });
});

const trade = (ms: number, side: Trade["side"], qty: number, price: number): Trade => ({
  id: ms,
  ts_us: ms * 1e3,
  side,
  qty,
  price,
});

describe("trades", () => {
  const trades = [
    trade(900, "buy", 9, 50),
    trade(1000, "buy", 1, 100),
    trade(1400, "buy", 3, 104),
    trade(1499, "sell", 2, 99),
    trade(1500, "buy", 5, 101),
    trade(2100, "buy", 7, 90),
  ];

  it("are totalled by period and side at their average price", () => {
    expect(groupTrades(trades, 1100, 2000, 500)).toEqual([
      { time: 1250, side: "buy", qty: 4, price: 103 },
      { time: 1250, side: "sell", qty: 2, price: 99 },
      { time: 1750, side: "buy", qty: 5, price: 101 },
    ]);
  });

  it("do not regroup as the view moves", () => {
    const a = groupTrades(trades, 1000, 2000, 500);
    const b = groupTrades(trades, 1123, 2000, 500);
    expect(b).toEqual(a);
  });
});

describe("walls", () => {
  const ended = {
    type: "WALL_ENDED",
    bucket_ticks: 200,
    side: "bid",
    price: 98,
    at_us: 9_000_000,
    duration_us: 4_000_000,
    qty: 12,
  } as LiquidityEvent;
  const open = {
    bucket_ticks: 200,
    side: "ask",
    price: 104,
    opened_us: 8_000_000,
    peak_qty: 30,
  } as Wall;

  it("span from appearance to end, or stay open", () => {
    const events = [
      ended,
      { ...ended, type: "LARGE_WALL" as const },
      { ...ended, bucket_ticks: 1 },
    ];
    expect(wallSpans(events, [open, { ...open, bucket_ticks: 1 }], 200)).toEqual([
      { side: "bid", price: 98, from: 5000, to: 9000, peak: 12 },
      { side: "ask", price: 104, from: 8000, to: null, peak: 30 },
    ]);
  });
});
