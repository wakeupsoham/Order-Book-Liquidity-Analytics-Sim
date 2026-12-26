import { describe, expect, it } from "vitest";
import { cellAt, type Column, decodeColumns, mergeColumns, rowAt } from "./column.ts";
import { packCells } from "./renderer.ts";
import { encodeColumn, join, makeColumn, random } from "./testing.ts";

const book = makeColumn(
  1000,
  1250,
  { first: 97, average: [1, 0, 3], peak: [2, 0, 4] },
  { first: 101, average: [5, NaN], peak: [6, NaN] },
);

describe("decoding", () => {
  it("reads columns laid end to end", () => {
    const other = makeColumn(
      1250,
      1500,
      { first: 97, average: [7] },
      { first: 100, average: [] },
      0.05,
    );
    const got = decodeColumns(join(encodeColumn(book, 4), encodeColumn(other, 5)));
    expect(got).toHaveLength(2);
    expect({ ...got[0], cells: [...got[0]!.cells] }).toEqual({
      ...book,
      cells: [...book.cells],
    });
    expect([got[1]!.bidFirst, got[1]!.askFirst, got[1]!.bin]).toEqual([97, 100, 0.05]);
    expect(decodeColumns(new ArrayBuffer(0))).toEqual([]);
  });

  it("refuses data that is damaged or from another version", () => {
    const whole = encodeColumn(book);
    expect(() => decodeColumns(whole.slice(0, 60))).toThrow("cut short");
    expect(() => decodeColumns(whole.slice(0, whole.byteLength - 4))).toThrow("wrong length");
    const version = whole.slice(0);
    new DataView(version).setUint16(0, 9, true);
    expect(() => decodeColumns(version)).toThrow("format 9");
    const endless = whole.slice(0);
    new DataView(endless).setUint32(12, 0, true);
    expect(() => decodeColumns(endless)).toThrow("wrong length");
  });
});

describe("reading a row", () => {
  it("tells empty from unknown", () => {
    expect(cellAt(book, "bid", 97)).toEqual({ average: 1, peak: 2 });
    expect(rowAt(book, 98)).toMatchObject({ average: 0, peak: 0 });
    expect(rowAt(book, 100)).toMatchObject({ peak: 0 }); // inside the spread
    expect(rowAt(book, 101)).toEqual({ average: 5, peak: 6, side: "ask" });
    expect(rowAt(book, 102)).toBeNull(); // the book did not reach here
    expect(rowAt(book, 96)).toBeNull(); // beyond the band
    expect(rowAt(book, 103)).toBeNull();
  });

  it("gives the graphics card the same values", () => {
    expect([...packCells(book)]).toEqual([1, 2, 0, 0, 3, 4, 5, 6, -1, -1]);
  });
});

describe("merging", () => {
  it("weights by time and keeps the largest peak", () => {
    const a = makeColumn(0, 100, { first: 10, average: [4] }, { first: 12, average: [1] });
    const b = makeColumn(
      100,
      400,
      { first: 9, average: [2, 8], peak: [2, 30] },
      { first: 11, average: [6] },
    );
    const m = mergeColumns([a, b]);
    expect([m.start, m.end, m.bidFirst, m.bidRows, m.askFirst, m.askRows]).toEqual([
      0, 400, 9, 2, 11, 2,
    ]);
    expect(cellAt(m, "bid", 10)).toEqual({ average: 7, peak: 30 }); // (4·100 + 8·300) / 400
    // Row 9 was outside a's band, so only b's time counts.
    expect(cellAt(m, "bid", 9)).toEqual({ average: 2, peak: 2 });
    // Row 11 was known to be empty in a.
    expect(cellAt(m, "ask", 11)!.average).toBeCloseTo(4.5);
    expect(m.bestBid).toBe(b.bestBid);
  });

  it("agrees with a direct calculation on random columns", () => {
    const next = random(7);
    for (let round = 0; round < 200; round++) {
      let at = 0;
      const columns: Column[] = Array.from({ length: 1 + Math.floor(next() * 6) }, () => {
        const start = at;
        at += 1 + Math.floor(next() * 250);
        const side = () =>
          Array.from({ length: Math.floor(next() * 6) }, () =>
            next() < 0.15 ? NaN : Math.floor(next() * 50),
          );
        const middle = 50 + Math.floor(next() * 4);
        const bids = side();
        return makeColumn(
          start,
          at,
          { first: middle - bids.length, average: bids },
          { first: middle + Math.floor(next() * 3), average: side() },
        );
      });
      const merged = mergeColumns(columns);
      for (const side of ["bid", "ask"] as const) {
        for (let row = 40; row < 65; row++) {
          const known = columns.filter((c) => cellAt(c, side, row) !== null);
          const got = cellAt(merged, side, row);
          const time = known.reduce((t, c) => t + c.end - c.start, 0);
          if (time === 0) {
            expect(got).toBeNull();
            continue;
          }
          const area = known.reduce(
            (sum, c) => sum + cellAt(c, side, row)!.average * (c.end - c.start),
            0,
          );
          expect(got!.average).toBeCloseTo(area / time, 3);
          expect(got!.peak).toBe(Math.max(...known.map((c) => cellAt(c, side, row)!.peak)));
        }
      }
    }
  });
});
