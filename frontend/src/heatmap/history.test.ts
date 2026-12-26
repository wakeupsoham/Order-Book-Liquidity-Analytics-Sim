import { describe, expect, it } from "vitest";
import { type Column, mergeColumns } from "./column.ts";
import { HeatmapHistory } from "./history.ts";
import { makeColumn } from "./testing.ts";

const T = 1_000_000_000_000;
const column = (i: number, qty = i + 1, from = 0, to = 250, bin = 1): Column =>
  makeColumn(
    T + i * 250 + from,
    T + i * 250 + to,
    { first: 9, average: [qty] },
    { first: 11, average: [1] },
    bin,
  );
const contents = (h: HeatmapHistory, level = 0) => {
  const l = h.levels[level]!;
  return Array.from({ length: l.count - l.first }, (_, i) => l.at(l.first + i));
};

describe("HeatmapHistory", () => {
  it("keeps merged levels equal to merging the columns directly", () => {
    const h = new HeatmapHistory(900_000, 250);
    const raw = Array.from({ length: 41 }, (_, i) => column(i));
    for (const c of raw) h.merge([c]);
    expect(contents(h)).toEqual(raw);
    for (const [level, factor] of [
      [1, 4],
      [2, 16],
    ] as const) {
      const expected = [];
      for (let i = 0; i < raw.length; i += factor) {
        expected.push(mergeColumns(raw.slice(i, i + factor)));
      }
      expect(contents(h, level)).toEqual(expected);
    }
  });

  it("never merges across an outage", () => {
    const h = new HeatmapHistory(900_000, 250);
    h.merge([column(0), column(1, 5, 0, 100), column(1, 5, 180, 250), column(2)]);
    expect(contents(h, 1).map((c) => [c.start - T, c.end - T])).toEqual([
      [0, 350],
      [430, 750],
    ]);
  });

  it("groups by time in spite of jittering clocks", () => {
    const h = new HeatmapHistory(900_000, 250);
    const raw = Array.from({ length: 8 }, (_, i) =>
      makeColumn(
        T + i * 250 - (i % 2 ? -0.003 : 0.002),
        T + (i + 1) * 250,
        { first: 9, average: [1] },
        { first: 11, average: [1] },
      ),
    );
    h.merge(raw);
    expect(h.levels[1]!.count).toBe(2);
  });

  it("ignores repeats and fills holes in order", () => {
    const h = new HeatmapHistory(900_000, 250);
    const all = Array.from({ length: 10 }, (_, i) => column(i));
    h.merge(all.slice(0, 3));
    h.merge(all.slice(6));
    const { generation } = h.levels[0]!;
    h.merge(all.slice(1, 3)); // nothing new
    expect(h.levels[0]!.generation).toBe(generation);
    h.merge(all.slice(2, 8));
    expect(contents(h)).toEqual(all);
    expect(h.levels[0]!.generation).not.toBe(generation); // must be drawn afresh
    expect(contents(h, 1)).toHaveLength(3);
  });

  it("is bounded, dropping the oldest", () => {
    const h = new HeatmapHistory(10_000, 250);
    for (let i = 0; i < 500; i++) h.merge([column(i)]);
    const { capacity } = h.levels[0]!;
    expect(capacity).toBeLessThan(60);
    expect(contents(h)).toEqual(
      Array.from({ length: capacity }, (_, i) => column(500 - capacity + i)),
    );
  });

  it("starts again when the row height changes", () => {
    const h = new HeatmapHistory(900_000, 250);
    h.merge([column(0), column(1)]);
    h.merge([column(2, 1, 0, 250, 0.5)]);
    expect(contents(h).map((c) => c.bin)).toEqual([0.5]);
  });

  it("finds the column at a time, and nothing during an outage", () => {
    const h = new HeatmapHistory(900_000, 250);
    h.merge([column(0), column(1), column(5)]);
    const l = h.levels[0]!;
    expect(l.covering(T + 260)).toEqual(column(1));
    expect(l.covering(T + 700)).toBeNull();
    expect(l.covering(T - 1)).toBeNull();
    expect(l.covering(T + 5000)).toBeNull();
    expect([...l.between(T + 100, T + 1250)]).toEqual([column(0), column(1)]);
  });

  it("chooses columns at least a pixel wide", () => {
    const h = new HeatmapHistory(900_000, 250);
    expect([100, 250, 251, 1000, 1001, 9999].map((ms) => h.levels.indexOf(h.levelFor(ms)))).toEqual(
      [0, 0, 1, 1, 2, 2],
    );
  });
});
