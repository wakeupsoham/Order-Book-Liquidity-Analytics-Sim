/** The colours on screen, checked against known data. The server is simulated,
 *  so that every quantity is known. */

import { expect, type Page, test } from "@playwright/test";
import { colorTable, cssColor, intensity, NO_DATA } from "../src/heatmap/colors.ts";
import type { Column } from "../src/heatmap/column.ts";
import { encodeColumn, join, makeColumn } from "../src/heatmap/testing.ts";

const SYMBOL = "TESTUSDT";
const BIN = 0.1;
const NOW = Date.now();

/** 60 seconds: a bid wall that leaves half way, ask rows of growing size, an
 *  outage from 20 to 30 seconds ago, and rows above 100.7 that are not known. */
function columns(): Column[] {
  const out: Column[] = [];
  for (let i = 0; i < 240; i++) {
    const ago = 60_000 - i * 250;
    if (ago > 20_000 && ago <= 30_000) continue;
    const bids = Array.from({ length: 10 }, () => 1);
    bids[4] = ago > 40_000 ? 8 : 0;
    const asks = [1, 2, 3, 4, 5, 6, 7, NaN, NaN, NaN];
    out.push(
      makeColumn(
        NOW - ago,
        NOW - ago + 250,
        { first: 990, average: bids },
        { first: 1000, average: asks },
        BIN,
      ),
    );
  }
  return out;
}

async function simulate(page: Page): Promise<void> {
  const status = () => ({
    symbol: SYMBOL, state: "LIVE", valid: true, data_age_ms: 5,
    exchange_ts_us: Date.now() * 1000, server_ts_us: Date.now() * 1000,
  }); // prettier-ignore
  const flow = {
    window_s: 10, coverage: 1, spread_bps_mean: 1, spread_bps_stddev: 0, realized_vol_bps: 0,
    imbalance_mean: 0, imbalance_stddev: 0, concentration_mean: 0, buy_qty: 0, sell_qty: 0,
    buy_count: 0, sell_count: 0, large_count: 0, mean_trade_qty: null, trade_imbalance: null,
    ofi: 0, ofi_updates: 0, ofi_normalized: null,
  }; // prettier-ignore
  const metrics = {
    book: null, bid_concentration: null, ask_concentration: null, windows: [flow], detectors: [],
  }; // prettier-ignore
  const json = (path: string, body: object) =>
    page.route(`**/api/${path}*`, (route) => route.fulfill({ json: body }));
  await json("config", {
    symbols: [
      { symbol: SYMBOL, venue: "test", session_id: "s", price_decimals: 2, qty_decimals: 3 },
    ],
    heatmap: { column_ms: 250 }, analytics: {},
    book_interval_ms: 100, analytics_interval_ms: 200, history_s: 60, heatmap_history_s: 60,
  }); // prettier-ignore
  await json("trades/recent", { ...status(), type: "trades", trades: [] });
  await json("analytics/current", { ...status(), type: "analytics", metrics });
  await json("analytics/history", { ...status(), points: [] });
  await page.route("**/api/heatmap*", (route) =>
    route.fulfill({
      contentType: "application/octet-stream",
      body: Buffer.from(join(...columns().map((c, i) => encodeColumn(c, i)))),
    }),
  );
  await page.routeWebSocket(/\/ws\//, (ws) => {
    const beat = () => ws.send(JSON.stringify({ type: "heartbeat", ...status() }));
    beat();
    const timer = setInterval(beat, 500);
    ws.onClose(() => clearInterval(timer));
  });
}

const channels = (css: string) => css.match(/[\d.]+/g)!.map(Number);
const hex = (h: string) => [1, 3, 5].map((i) => parseInt(h.slice(i, i + 2), 16));

test("colours match the quantities they stand for", async ({ page }) => {
  await simulate(page);
  await page.goto("/");
  for (const name of ["Quotes", "Trades", "Events"]) {
    await page.getByRole("button", { name, exact: true }).click();
  }
  await page.getByRole("button", { name: "1m" }).click();
  await page.getByRole("button", { name: "±50" }).click();
  // Zoom out in price, then stop following time so that the picture holds still.
  await page.getByRole("application").focus();
  for (let i = 0; i < 3; i++) await page.keyboard.press("Shift+-");
  await page.keyboard.press("ArrowLeft");
  await expect(page.getByText(/bids 0/)).toContainText("8.000+");
  await page.waitForTimeout(1200);

  const heat = page.locator("[role=application] canvas").first();
  const box = (await heat.boundingBox())!;
  const width = Math.floor(box.width);
  const height = Math.floor(box.height);
  await page.mouse.move(5, 5);
  // Only the heat map: hide the grid drawn over it.
  await page.addStyleTag({ content: "[role=application] canvas:last-child{opacity:0}" });
  const png = (await heat.screenshot()).toString("base64");
  const pixels = await page.evaluate(
    async ({ png, width }) => {
      const image = await createImageBitmap(
        await (await fetch(`data:image/png;base64,${png}`)).blob(),
      );
      const canvas = new OffscreenCanvas(image.width, image.height);
      const context = canvas.getContext("2d")!;
      context.drawImage(image, 0, 0);
      const { data } = context.getImageData(0, 0, image.width, image.height);
      return { data: [...data], width: image.width, scale: image.width / width };
    },
    { png, width },
  );
  const colorAt = (x: number, y: number) => {
    const at = 4 * (Math.round(y * pixels.scale) * pixels.width + Math.round(x * pixels.scale));
    return pixels.data.slice(at, at + 3);
  };

  const table = colorTable("sides");
  const seen = new Set<string>();
  let checked = 0;
  const tooltip = page.getByRole("tooltip");
  for (let i = 0; i < 130; i++) {
    const x = Math.floor(((i * 37) % 97) * (width / 97)) + 3;
    const y = Math.floor(((i * 61) % 89) * (height / 89)) + 3;
    await page.mouse.move(box.x + x, box.y + y);
    await expect(tooltip).toBeVisible();
    const color = colorAt(x, y);
    // A border between rows: the pointer and the middle of its pixel may differ.
    if ([-1, 1].some((d) => colorAt(x, y + d).join() !== color.join())) continue;
    checked += 1;
    const names = await tooltip.locator("dt").allInnerTexts();
    const values = await tooltip.locator("dd").allInnerTexts();
    const text: Partial<Record<string, string>> = Object.fromEntries(
      names.map((name, k) => [name, values[k]]),
    );
    let expected: number[];
    if (text.Book === "no valid data" || text.Displayed === "not known") {
      expected = hex(NO_DATA);
      seen.add(text.Book ? "outage" : "unknown");
    } else {
      const side = text.Bids ? "bid" : "ask";
      const quantity = Number(text.Bids ?? text.Asks ?? 0);
      const low = Number((text.Price ?? "").split(" ")[0]);
      // First that the tooltip tells the truth, then that the colour agrees.
      const row = Math.round(low / BIN);
      if (row >= 1000) expect(quantity).toBeCloseTo(row - 999, 3);
      else if (row !== 994) expect(quantity).toBe(1);
      expected = channels(cssColor(table, side, intensity(quantity, 8, "sqrt")));
      seen.add(`${side} ${quantity}`);
    }
    const off = Math.max(...expected.map((v, c) => Math.abs(v - (color[c] ?? NaN))));
    expect(
      off,
      `${JSON.stringify(text)} at ${x},${y}: ${color.join()} for ${expected.join()}`,
    ).toBeLessThan(4);
  }
  expect(checked).toBeGreaterThan(60);
  for (const kind of ["outage", "unknown", "bid 1", "bid 8", "ask 0", "ask 1", "ask 7"]) {
    expect([...seen]).toContain(kind);
  }
});
