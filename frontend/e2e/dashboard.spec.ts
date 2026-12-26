/** The built interface in a browser, on the real server and a fake exchange. */

import { expect, type Page, test } from "@playwright/test";

const control = async (action: string) => {
  const response = await fetch(`http://127.0.0.1:8032/${action}`, { method: "POST" });
  expect(response.ok).toBe(true);
};
const connection = (page: Page) => page.locator("header [role=status]");
const map = (page: Page) => page.getByRole("application");
const book = (page: Page) => page.getByRole("table", { name: "Order book" });

let problems: string[] = [];
test.beforeEach(async ({ page }) => {
  problems = [];
  page.on("pageerror", (e) => problems.push(e.message));
  await page.goto("/");
  await expect(connection(page)).toContainText("LIVE");
});
test.afterEach(() => {
  expect(problems).toEqual([]);
});

test("every panel fills with live data", async ({ page }) => {
  const rows = (side: string) => book(page).getByRole("rowgroup", { name: side }).getByRole("row");
  await expect(rows("Asks")).toHaveCount(20);
  await expect(rows("Bids")).toHaveCount(20);
  const prices = async (side: string) =>
    (await rows(side).getByRole("cell").allInnerTexts())
      .filter((_, i) => i % 3 === 0)
      .map((s) => Number(s.replace(",", "")));
  // One reading of the page, because the book changes ten times a second.
  await page.clock.pauseAt(Date.now() + 1000);
  const [asks, bids] = [await prices("Asks"), await prices("Bids")];
  await page.clock.resume();
  expect(asks).toEqual([...asks].sort((a, b) => b - a));
  expect(bids).toEqual([...bids].sort((a, b) => b - a));

  await expect(
    page.getByRole("region", { name: "Trades" }).getByText("▼ Sell").first(),
  ).toBeVisible();
  const analytics = page.getByRole("region", { name: "Analytics" });
  await expect(analytics.getByRole("row", { name: /^Mid/ })).toContainText(/\d\d\.\d{3}/);
  await expect(analytics.getByRole("row", { name: /^Aggressive sells/ })).toContainText(/\d/);
  const events = page.getByRole("region", { name: "Liquidity events" });
  await expect(events.getByRole("row").first()).toBeVisible({ timeout: 20_000 });
});

test("a quiet exchange is never shown as live", async ({ page }) => {
  await expect(book(page)).toBeVisible();
  await control("stall");
  try {
    await expect(connection(page)).toContainText("STALE");
    await expect(page.getByText("not valid", { exact: true })).toBeVisible();
    await expect(book(page)).toBeHidden();
    await expect(page.getByLabel("Mid price")).toHaveText("–");
    await expect(page.getByText(/STALE: not live/)).toBeVisible();
    await expect(page.getByText("No valid order book to measure.")).toBeVisible();
  } finally {
    await control("resume");
  }
  await expect(connection(page)).toContainText("LIVE", { timeout: 15_000 });
  await expect(book(page)).toBeVisible();
});

test("losing the server is noticed, and recovered from without reloading", async ({ page }) => {
  await control("down");
  try {
    await expect(connection(page)).toContainText("DISCONNECTED");
    await expect(book(page)).toBeHidden();
  } finally {
    await control("up");
  }
  await expect(connection(page)).toContainText("LIVE", { timeout: 20_000 });
  await expect(book(page)).toBeVisible();
  await expect(page.getByRole("alert")).toHaveCount(0);
});

test("the heat map can be explored and returned to live", async ({ page }) => {
  const box = (await map(page).boundingBox())!;
  const live = page.getByRole("button", { name: /Following the market|Return to live/ });
  await expect(live).toHaveText("Following the market");
  await page.mouse.move(box.x + box.width * 0.8, box.y + 150);
  await expect(page.getByRole("tooltip")).toContainText("Time");
  await page.mouse.down();
  await page.mouse.move(box.x + box.width * 0.9, box.y + 180, { steps: 5 });
  await page.mouse.up();
  await expect(live).toHaveText("Return to live");
  await live.click();
  await expect(live).toHaveText("Following the market");

  await map(page).focus();
  await page.keyboard.press("ArrowUp");
  await expect(live).toHaveText("Return to live");
  await page.keyboard.press("Home");
  await expect(live).toHaveText("Following the market");

  await page.getByRole("button", { name: "1m" }).click();
  await expect(async () => {
    // There is nothing to go back to until some history has built up.
    await map(page).press("ArrowLeft");
    await expect(live).toHaveText("Return to live", { timeout: 200 });
  }).toPass({ timeout: 15_000 });
  await live.click();

  await page.mouse.move(box.x + 300, box.y + 150);
  await page.mouse.wheel(0, 200);
  await expect(page.getByRole("button", { name: "1m" })).toHaveAttribute("aria-pressed", "false");
});

test("selecting an event shows it on the heat map", async ({ page }) => {
  const events = page.getByRole("region", { name: "Liquidity events" });
  await events.getByRole("row").getByRole("button").first().click({ timeout: 20_000 });
  await expect(page.getByRole("button", { name: "Return to live" })).toBeVisible();

  // Turning a kind off removes it from the list.
  await events.getByRole("button", { name: "+ Added" }).click();
  await expect(events.getByText("Liquidity added")).toHaveCount(0);
});

test("settings survive a reload", async ({ page }) => {
  await page.getByLabel("Scale").selectOption("log");
  await page.getByRole("button", { name: "±25" }).click();
  await page.reload();
  await expect(page.getByLabel("Scale")).toHaveValue("log");
  await expect(page.getByRole("button", { name: "±25" })).toHaveAttribute("aria-pressed", "true");
});

test("the heat map returns after the graphics card is reset", async ({ page }) => {
  const canvas = page.locator("[role=application] canvas").first();
  await page.waitForTimeout(1500);
  const before = await canvas.screenshot();
  await canvas.evaluate((c: HTMLCanvasElement) => {
    const extension = c.getContext("webgl2")!.getExtension("WEBGL_lose_context")!;
    extension.loseContext();
    setTimeout(() => extension.restoreContext(), 1000);
  });
  await expect(page.getByText(/graphics card was reset/)).toBeVisible();
  await expect(page.getByText(/graphics card was reset/)).toBeHidden();
  await page.waitForTimeout(500);
  const after = await canvas.screenshot();
  // A blank canvas compresses to almost nothing.
  expect(after.length).toBeGreaterThan(before.length / 2);
});

test("nothing is cut off on a phone", async ({ page }) => {
  await page.setViewportSize({ width: 390, height: 800 });
  await expect(map(page)).toBeVisible();
  const overflow = () =>
    page.evaluate(
      () => document.documentElement.scrollWidth - document.documentElement.clientWidth,
    );
  await expect.poll(overflow).toBe(0);
});
