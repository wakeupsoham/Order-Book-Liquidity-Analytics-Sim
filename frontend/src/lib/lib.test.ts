import { describe, expect, it } from "vitest";
import { duration, price, quantity, signed } from "./format.ts";
import { DEFAULTS, restore } from "./settings.ts";

describe("numbers", () => {
  it("keep four digits and never overstate zero", () => {
    expect(
      [0, 0.00002, 0.0123, 0.99999, 1.5, 12.345, 123.45, 9999, 12_345, 2_500_000].map(quantity),
    ).toEqual([
      "0", "<0.0001", "0.0123", "1.000", "1.500", "12.35", "123.5", "9999", "12.3k", "2.50M",
    ]); // prettier-ignore
    expect(price(48531.8, 2)).toBe("48,531.80");
    expect([signed(1, "1"), signed(-1, "-1"), signed(0, "0"), signed(-0.001, "-0.00")]).toEqual([
      "+1",
      "−1",
      "0",
      "0.00",
    ]);
    expect([40, 1500, 61_000, 3_700_000].map(duration)).toEqual([
      "40 ms",
      "1.5 s",
      "1m 01s",
      "1h 01m",
    ]);
  });
});

describe("saved settings", () => {
  it("are restored, except for what is no longer valid", () => {
    expect(restore(JSON.stringify({ ...DEFAULTS, curve: "log", quotes: false }))).toEqual({
      ...DEFAULTS,
      curve: "log",
      quotes: false,
    });
    const odd = { curve: "cubic", halfBps: "10", kinds: ["wall", "gone"], other: 1 };
    expect(restore(JSON.stringify(odd))).toEqual({ ...DEFAULTS, kinds: ["wall"] });
    for (const bad of [null, "", "{", "3", '{"spanMs":-5}']) expect(restore(bad)).toEqual(DEFAULTS);
  });
});
