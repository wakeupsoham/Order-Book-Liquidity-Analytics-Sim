/** The heat map and everything drawn over it. Runs outside React: it redraws when
 *  something changed, at most once per screen refresh. */

import { type EventKind, EVENT_KINDS, KIND_OF } from "../lib/events.ts";
import { price as priceText, quantity, time as timeText } from "../lib/format.ts";
import type { Market } from "../services/market.ts";
import { linkStatus } from "../services/status.ts";
import type { HistoryPoint, LiquidityEvent } from "../types/api.ts";
import { groupTrades, lowerBound, type TradeGroup, wallSpans } from "./activity.ts";
import { priceStep, ticks, timeStep } from "./axis.ts";
import { type Cell, cellAt, type Column, rowAt } from "./column.ts";
import { type Curve, niceCeil, type Palette } from "./colors.ts";
import type { Level } from "./history.ts";
import { HeatmapRenderer, type Measure } from "./renderer.ts";
import { followPrice, pan, type Range, resolve, type View, zoomPrice, zoomTime } from "./view.ts";
import { HEATMAP_MS } from "../services/market.ts";

export type Strip = "volume" | "imbalance" | "ofi" | "volatility" | "none";

export interface ChartSettings {
  palette: Palette;
  curve: Curve;
  measure: Measure;
  /** Share of the visible quantities that lie below the top of the scale. */
  saturation: number;
  strip: Strip;
  quotes: boolean;
  trades: boolean;
  events: boolean;
  kinds: readonly EventKind[];
  /** Which detector's events are shown. */
  bucket: number | null;
}

export interface Hover {
  x: number;
  y: number;
  /** Width of the whole chart. */
  width: number;
  time: number;
  /** The prices of the row under the pointer. */
  lowest: number;
  highest: number;
  cell: (Cell & { side: "bid" | "ask" }) | null;
  covered: boolean;
  quote: { bid: number; ask: number } | null;
  event: LiquidityEvent | null;
  strip: string | null;
}

export interface FrameStats {
  drawn: number;
  p50: number;
  p95: number;
  max: number;
}

export interface ChartCallbacks {
  onHover(hover: Hover | null): void;
  onView(view: View): void;
  /** Quantity at the top of the colour scale. */
  onScale(max: number): void;
  onStats(stats: FrameStats): void;
  onError(message: string | null): void;
}

const AXIS_W = 70;
const PROFILE_W = 64;
const AXIS_H = 20;
const STRIP_H = 64;
const REDRAW_MS = 250;
const SCALE_MS = 1_000;
const KEPT_FRAMES = 600;

const INK = {
  text: "#a3abb6",
  strong: "#e8ebef",
  grid: "rgba(255,255,255,0.055)",
  rule: "#2a3038",
  surface: "#0f1216",
  bid: "#84b9f3",
  ask: "#f7a57a",
  halo: "rgba(5,7,10,0.85)",
};
const FONT = '11px "IBM Plex Sans Condensed", sans-serif';

interface Layout {
  width: number;
  height: number;
  plotW: number;
  plotH: number;
  stripTop: number;
  stripH: number;
}

export class HeatmapChart {
  private readonly host: HTMLElement;
  private readonly heat = document.createElement("canvas");
  private readonly over = document.createElement("canvas");
  private readonly ctx: CanvasRenderingContext2D;
  private readonly callbacks: ChartCallbacks;
  private renderer: HeatmapRenderer | null = null;
  private market: Market;
  private settings: ChartSettings;
  private view: View;

  private frame = 0;
  private size = { width: 0, height: 0 };
  private layout: Layout = { width: 0, height: 0, plotW: 0, plotH: 0, stripTop: 0, stripH: 0 };
  private range: Range = { t0: 0, t1: 1, p0: 0, p1: 1 };
  private level: Level;
  private following: number | null = null;
  private scaleMax = 0;
  private scaledAt = -Infinity;
  private pointer: { x: number; y: number } | null = null;
  private drag: { x: number; y: number; range: Range; view: View; axis: boolean } | null = null;
  private markers: { x: number; y: number; event: LiquidityEvent }[] = [];
  private frameTimes: number[] = [];
  private drawn = 0;
  private readonly cleanups: (() => void)[] = [];
  private unsubscribe: (() => void)[] = [];

  constructor(
    host: HTMLElement,
    market: Market,
    settings: ChartSettings,
    view: View,
    callbacks: ChartCallbacks,
  ) {
    this.host = host;
    this.market = market;
    this.settings = settings;
    this.view = view;
    this.callbacks = callbacks;
    this.level = market.heatmap.levels[0]!;
    this.ctx = this.over.getContext("2d")!;
    for (const canvas of [this.heat, this.over]) {
      canvas.style.cssText = "position:absolute;left:0;top:0;display:block";
      host.append(canvas);
    }
    this.over.style.touchAction = "none";
    this.start();
    this.listen();
    this.watchMarket();
  }

  destroy(): void {
    cancelAnimationFrame(this.frame);
    for (const f of [...this.cleanups, ...this.unsubscribe]) f();
    this.renderer?.forget();
    this.heat.remove();
    this.over.remove();
  }

  setMarket(market: Market): void {
    if (market === this.market) return;
    this.market = market;
    this.renderer?.forget();
    this.following = null;
    this.scaledAt = -Infinity;
    this.watchMarket();
    this.redraw();
  }

  setSettings(settings: ChartSettings): void {
    this.settings = settings;
    this.scaledAt = -Infinity;
    this.redraw();
  }

  setView(view: View): void {
    this.view = view;
    this.redraw();
  }

  /** Bring a moment and price into view. */
  focus(timeMs: number, price: number): void {
    const inside = price > this.range.p0 && price < this.range.p1;
    this.changeView({
      ...this.view,
      end: timeMs + this.view.spanMs / 2,
      centre: inside ? (this.range.p0 + this.range.p1) / 2 : price,
    });
  }

  /** Keyboard control. Returns whether the key was used. */
  key(key: string, shift: boolean): boolean {
    const { t0, t1, p0, p1 } = this.range;
    const middle = { t: (t0 + t1) / 2, p: (p0 + p1) / 2 };
    const zoom = (factor: number) =>
      this.changeView(
        shift
          ? zoomPrice(this.view, this.range, factor, middle.p)
          : zoomTime(this.view, this.range, factor, middle.t, HEATMAP_MS),
      );
    switch (key) {
      case "ArrowLeft": this.panBy({ ms: -(t1 - t0) / 10 }); break;
      case "ArrowRight": this.panBy({ ms: (t1 - t0) / 10 }); break;
      case "ArrowUp": this.panBy({ price: (p1 - p0) / 10 }); break;
      case "ArrowDown": this.panBy({ price: -(p1 - p0) / 10 }); break;
      case "+": case "=": zoom(1 / 1.3); break;
      case "-": case "_": zoom(1.3); break;
      case "Home": this.goLive(); break;
      default: return false;
    } // prettier-ignore
    return true;
  }

  goLive(): void {
    this.changeView({ ...this.view, end: null, centre: null });
  }

  // --- Setup ---------------------------------------------------------------

  private start(): void {
    try {
      this.renderer = new HeatmapRenderer(this.heat);
      this.callbacks.onError(null);
    } catch (error) {
      this.renderer = null;
      this.callbacks.onError(error instanceof Error ? error.message : String(error));
    }
  }

  private watchMarket(): void {
    for (const f of this.unsubscribe) f();
    const { heatmapRevision, trades, events, points } = this.market;
    this.unsubscribe = [heatmapRevision, trades, events, points].map((s) =>
      s.subscribe(this.redraw),
    );
  }

  private listen(): void {
    const on = <K extends keyof HTMLElementEventMap>(
      target: HTMLElement,
      type: K,
      handler: (event: HTMLElementEventMap[K]) => void,
      options?: AddEventListenerOptions,
    ) => {
      target.addEventListener(type, handler, options);
      this.cleanups.push(() => target.removeEventListener(type, handler, options));
    };
    on(this.over, "pointermove", this.onPointerMove);
    on(this.over, "pointerdown", this.onPointerDown);
    on(this.over, "pointerup", () => (this.drag = null));
    on(this.over, "pointercancel", () => (this.drag = null));
    on(this.over, "pointerleave", () => {
      this.pointer = null;
      this.redraw();
    });
    on(this.over, "dblclick", () => this.goLive());
    on(this.over, "wheel", this.onWheel, { passive: false });
    const lost = (event: Event) => {
      event.preventDefault(); // allows it to be restored
      this.renderer = null;
      this.callbacks.onError("The graphics card was reset. Waiting for it to return.");
    };
    const restored = () => {
      this.start();
      this.redraw();
    };
    this.heat.addEventListener("webglcontextlost", lost);
    this.heat.addEventListener("webglcontextrestored", restored);

    const observer = new ResizeObserver(([entry]) => {
      this.size = { width: entry!.contentRect.width, height: entry!.contentRect.height };
      this.redraw();
    });
    observer.observe(this.host);
    // Time passes even when nothing arrives, and an outage must be seen to grow.
    const timer = setInterval(this.redraw, REDRAW_MS);
    const stats = setInterval(this.reportStats, 1_000);
    this.cleanups.push(() => {
      observer.disconnect();
      clearInterval(timer);
      clearInterval(stats);
    });
    void document.fonts.ready.then(this.redraw);
  }

  // --- Input ---------------------------------------------------------------

  private position(event: MouseEvent): { x: number; y: number } {
    const box = this.over.getBoundingClientRect();
    return { x: event.clientX - box.left, y: event.clientY - box.top };
  }

  private onPointerMove = (event: PointerEvent): void => {
    this.pointer = this.position(event);
    if (this.drag) {
      const { x, y, range, view, axis } = this.drag;
      const { plotW, plotH } = this.layout;
      const dy = this.pointer.y - y;
      if (axis) {
        const middle = (range.p0 + range.p1) / 2;
        this.changeView(zoomPrice(view, range, Math.exp(dy / 150), middle));
      } else {
        const dx = this.pointer.x - x;
        const by = {
          ms: Math.abs(dx) > 2 ? (-dx / plotW) * (range.t1 - range.t0) : 0,
          price: Math.abs(dy) > 2 ? (dy / plotH) * (range.p1 - range.p0) : 0,
        };
        this.changeView(pan(view, range, by, this.limits()));
      }
    }
    this.redraw();
  };

  private onPointerDown = (event: PointerEvent): void => {
    if (event.button !== 0) return;
    const { x, y } = this.position(event);
    this.over.setPointerCapture(event.pointerId);
    this.drag = { x, y, range: this.range, view: this.view, axis: x > this.layout.plotW };
  };

  private onWheel = (event: WheelEvent): void => {
    event.preventDefault();
    const { x, y } = this.position(event);
    const { plotW, plotH } = this.layout;
    const { t0, t1, p0, p1 } = this.range;
    const unit = event.deltaMode === WheelEvent.DOM_DELTA_LINE ? 16 : 1;
    const dx = event.deltaX * unit;
    const dy = event.deltaY * unit;
    if (Math.abs(dx) > Math.abs(dy) && !event.shiftKey) {
      this.panBy({ ms: (dx / plotW) * (t1 - t0) });
      return;
    }
    // Some browsers turn Shift and a wheel into sideways scrolling.
    const factor = Math.exp((dy || dx) * 0.0015);
    if (event.shiftKey || event.ctrlKey || x > plotW) {
      const at = p1 - (Math.min(y, plotH) / plotH) * (p1 - p0);
      this.changeView(zoomPrice(this.view, this.range, factor, at));
    } else {
      const at = t0 + (x / plotW) * (t1 - t0);
      this.changeView(zoomTime(this.view, this.range, factor, at, HEATMAP_MS));
    }
  };

  private limits(): { now: number; oldest: number } {
    const raw = this.market.heatmap.levels[0]!;
    const now = this.market.now();
    return { now, oldest: raw.count > 0 ? raw.at(raw.first).start : now };
  }

  private panBy(by: { ms?: number; price?: number }): void {
    this.changeView(pan(this.view, this.range, by, this.limits()));
  }

  private changeView(view: View): void {
    this.view = view;
    this.callbacks.onView(view);
    this.redraw();
  }

  // --- Drawing -------------------------------------------------------------

  private redraw = (): void => {
    if (this.frame !== 0) return;
    this.frame = requestAnimationFrame(() => {
      this.frame = 0;
      const started = performance.now();
      this.draw();
      this.drawn += 1;
      this.frameTimes.push(performance.now() - started);
      if (this.frameTimes.length > KEPT_FRAMES) this.frameTimes.shift();
    });
  };

  private reportStats = (): void => {
    const sorted = [...this.frameTimes].sort((a, b) => a - b);
    if (sorted.length === 0) return;
    const pick = (q: number) => sorted[Math.min(sorted.length - 1, Math.floor(q * sorted.length))]!;
    this.callbacks.onStats({ drawn: this.drawn, p50: pick(0.5), p95: pick(0.95), max: pick(1) });
  };

  private resize(): void {
    const { width, height } = this.size;
    const stripH = this.settings.strip === "none" ? 0 : STRIP_H;
    const plotW = Math.max(0, width - AXIS_W - PROFILE_W);
    const plotH = Math.max(0, height - AXIS_H - stripH);
    this.layout = { width, height, plotW, plotH, stripTop: plotH, stripH };
    const ratio = window.devicePixelRatio;
    const fit = (canvas: HTMLCanvasElement, w: number, h: number) => {
      const [pw, ph] = [Math.round(w * ratio), Math.round(h * ratio)];
      if (canvas.width !== pw || canvas.height !== ph) {
        canvas.width = pw;
        canvas.height = ph;
        canvas.style.width = `${w}px`;
        canvas.style.height = `${h}px`;
      }
    };
    fit(this.heat, plotW, plotH);
    fit(this.over, width, height);
    this.ctx.setTransform(ratio, 0, 0, ratio, 0, 0);
  }

  private x = (time: number): number =>
    ((time - this.range.t0) / (this.range.t1 - this.range.t0)) * this.layout.plotW;

  private y = (price: number): number =>
    ((this.range.p1 - price) / (this.range.p1 - this.range.p0)) * this.layout.plotH;

  private draw(): void {
    this.resize();
    const { ctx, market, settings } = this;
    const { width, height, plotW, plotH } = this.layout;
    ctx.clearRect(0, 0, width, height);
    this.markers = [];
    const newest = market.heatmap.levels[0]!.newest;
    if (!newest || plotW < 50 || plotH < 50) {
      this.renderer?.draw(this.level, this.range, this.style(), this.tick);
      this.callbacks.onHover(null);
      return;
    }
    const mid = (newest.bestBid + newest.bestAsk) / 2;
    this.following = followPrice(this.following, mid, this.view.halfBps);
    // Whole columns, so that a still picture is not redrawn slightly shifted.
    const step = market.heatmap.columnMs;
    const now = Math.max(newest.end, Math.floor(market.now() / step) * step);
    this.range = resolve(this.view, now, this.following);
    this.level = market.heatmap.levelFor(
      (this.range.t1 - this.range.t0) / (plotW * window.devicePixelRatio),
    );
    this.updateScale();
    this.renderer?.draw(this.level, this.range, this.style(), this.tick);

    ctx.font = FONT;
    ctx.textBaseline = "middle";
    this.drawGrid();
    ctx.save();
    ctx.beginPath();
    ctx.rect(0, 0, plotW, plotH);
    ctx.clip();
    if (settings.events) this.drawWalls(now);
    if (settings.quotes) this.drawQuotes();
    if (settings.trades) this.drawTrades();
    if (settings.events) this.drawEvents();
    ctx.restore();
    const live = linkStatus(market.heard.heatmap.get(), performance.now()).valid;
    if (live) this.drawProfile(newest);
    if (settings.strip !== "none") this.drawStrip();
    if (live) this.tag(this.y(mid), this.priceLabel(mid, 1), INK.strong, "#0b0d10");
    this.drawPointer();
  }

  /** The smallest price step. */
  private get tick(): number {
    return 10 ** -this.market.info.price_decimals;
  }

  /** The heat map row that shows a price; see HeatmapRenderer.draw. */
  private row(price: number, bin: number): number {
    return Math.floor((price + this.tick / 2) / bin);
  }

  private style() {
    const { palette, curve, measure } = this.settings;
    return { palette, curve, measure, max: this.scaleMax };
  }

  /** Set the top of the colour scale from what is visible. */
  private updateScale(): void {
    const at = performance.now();
    if (at - this.scaledAt < SCALE_MS) return;
    const { t0, t1, p0, p1 } = this.range;
    const { level } = this;
    const from = level.search(t0);
    const to = level.search(t1);
    const every = Math.max(1, Math.floor((to - from) / 150));
    const values: number[] = [];
    for (let i = from; i < to; i += every) {
      const c = level.at(i);
      for (const [first, rows, offset] of [
        [c.bidFirst, c.bidRows, 0],
        [c.askFirst, c.askRows, 2 * c.bidRows],
      ] as const) {
        const start = Math.max(0, Math.floor(p0 / c.bin) - first);
        const end = Math.min(rows, Math.ceil(p1 / c.bin) - first);
        const base = offset + (this.settings.measure === "peak" ? rows : 0);
        for (let r = start; r < end; r++) {
          const v = c.cells[base + r]!;
          if (v > 0) values.push(v);
        }
      }
    }
    if (values.length === 0) return;
    const sorted = Float64Array.from(values).sort();
    const index = Math.min(sorted.length - 1, Math.floor(this.settings.saturation * sorted.length));
    const max = niceCeil(sorted[index]!);
    // Ignore small changes, or the whole picture would flicker.
    if (this.scaledAt === -Infinity || Math.abs(max / this.scaleMax - 1) > 0.15) {
      this.scaleMax = max;
      this.callbacks.onScale(max);
    }
    this.scaledAt = at;
  }

  private priceLabel(price: number, extra = 0): string {
    return priceText(price, this.market.info.price_decimals + extra);
  }

  private drawGrid(): void {
    const { ctx } = this;
    const { plotW, plotH, height, width, stripTop, stripH } = this.layout;
    const { t0, t1, p0, p1 } = this.range;
    ctx.fillStyle = INK.surface;
    ctx.fillRect(plotW, 0, width - plotW, height);
    ctx.fillRect(0, plotH, width, height - plotH);
    ctx.fillStyle = INK.grid;
    const step = priceStep(p1 - p0, plotH / 44, this.tick);
    const prices = ticks(p0, p1, step);
    for (const p of prices) ctx.fillRect(0, Math.round(this.y(p)), plotW, 1);
    const times = ticks(t0, t1, timeStep(t1 - t0, plotW / 90));
    for (const t of times) ctx.fillRect(Math.round(this.x(t)), 0, 1, plotH + stripH);
    ctx.fillStyle = INK.rule;
    ctx.fillRect(plotW, 0, 1, plotH + stripH);
    ctx.fillRect(plotW + PROFILE_W, 0, 1, plotH + stripH);
    ctx.fillRect(0, stripTop, width, 1);
    if (stripH) ctx.fillRect(0, plotH + stripH, width, 1);
    ctx.fillStyle = INK.text;
    ctx.textAlign = "left";
    for (const p of prices) {
      const y = this.y(p);
      if (y > 7 && y < plotH - 7) ctx.fillText(this.priceLabel(p), plotW + PROFILE_W + 6, y);
    }
    ctx.textAlign = "center";
    for (const t of times) {
      const x = this.x(t);
      if (x > 26 && x < plotW - 26) ctx.fillText(timeText(t), x, height - AXIS_H / 2);
    }
  }

  private drawQuotes(): void {
    const { ctx, level } = this;
    const { t0, t1 } = this.range;
    const columns = [...level.between(t0, t1)];
    const line = (priceOf: (c: Column) => number, color: string, width: number) => {
      ctx.beginPath();
      let end = NaN;
      for (const c of columns) {
        const y = Math.round(this.y(priceOf(c))) + 0.5;
        const x = this.x(c.start);
        if (Math.abs(c.start - end) < 1) ctx.lineTo(x, y);
        else ctx.moveTo(x, y); // an outage: do not join across it
        ctx.lineTo(this.x(c.end), y);
        end = c.end;
      }
      ctx.strokeStyle = INK.halo;
      ctx.lineWidth = width + 2;
      ctx.stroke();
      ctx.strokeStyle = color;
      ctx.lineWidth = width;
      ctx.stroke();
    };
    const newest = columns.at(-1);
    const apart = newest ? Math.abs(this.y(newest.bestBid) - this.y(newest.bestAsk)) : 0;
    if (apart >= 3) {
      line((c) => c.bestBid, INK.bid, 1);
      line((c) => c.bestAsk, INK.ask, 1);
    }
    if (apart < 3 || apart >= 8) line((c) => (c.bestBid + c.bestAsk) / 2, INK.strong, 1);
  }

  private tradeGroups(pixels: number): { groups: TradeGroup[]; periodMs: number } {
    const { t0, t1 } = this.range;
    const least = ((t1 - t0) / this.layout.plotW) * pixels;
    const periodMs = [250, 500, 1e3, 2e3, 5e3, 1e4, 15e3, 3e4, 6e4].find((p) => p >= least) ?? 12e4;
    // Whole periods are shifted from exchange time to receipt time.
    const lag = this.market.lagMs;
    const groups = groupTrades(this.market.trades.get(), t0 - lag, t1 - lag, periodMs);
    for (const g of groups) g.time += lag;
    return { groups, periodMs };
  }

  private drawTrades(): void {
    const { ctx } = this;
    const { groups } = this.tradeGroups(9);
    const largest = Math.max(...groups.map((g) => g.qty));
    ctx.lineWidth = 1;
    ctx.strokeStyle = INK.halo;
    for (const g of groups) {
      const r = Math.max(2, 9 * Math.sqrt(g.qty / largest));
      const x = this.x(g.time);
      const y = this.y(g.price);
      const up = g.side === "buy" ? -1 : 1;
      ctx.beginPath();
      ctx.moveTo(x, y + up * r);
      ctx.lineTo(x - r * 0.87, y - (up * r) / 2);
      ctx.lineTo(x + r * 0.87, y - (up * r) / 2);
      ctx.closePath();
      ctx.fillStyle = g.side === "buy" ? INK.bid : INK.ask;
      ctx.fill();
      if (r > 4) ctx.stroke(); // on small ones the outline would be all there is
    }
  }

  private shownEvents(): LiquidityEvent[] {
    const { kinds, bucket } = this.settings;
    const { t0, t1 } = this.range;
    const lag = this.market.lagMs;
    const events = this.market.events.get();
    const out: LiquidityEvent[] = [];
    for (let i = lowerBound(events, (t0 - lag) * 1e3, (e) => e.at_us); i < events.length; i++) {
      const e = events[i]!;
      if (e.at_us > (t1 - lag) * 1e3) break;
      if (e.bucket_ticks === bucket && kinds.includes(KIND_OF[e.type])) out.push(e);
    }
    return out;
  }

  private drawWalls(now: number): void {
    const { ctx, market } = this;
    const { kinds, bucket } = this.settings;
    if (!kinds.includes("wall") || bucket === null) return;
    const height = bucket * this.tick;
    const open = (market.analytics.get()?.metrics.detectors ?? []).flatMap((d) => d.walls);
    ctx.lineWidth = 1;
    for (const wall of wallSpans(market.events.get(), open, bucket)) {
      const x0 = this.x(wall.from + market.lagMs);
      const x1 = this.x(wall.to === null ? now : wall.to + market.lagMs);
      if (x1 < 0 || x0 > this.layout.plotW) continue;
      // Bid buckets are named by their lowest price and ask buckets by their highest.
      const highest = wall.side === "bid" ? wall.price + height - this.tick : wall.price;
      const top = this.y(highest + this.tick / 2);
      const h = Math.max(3, (height / (this.range.p1 - this.range.p0)) * this.layout.plotH);
      ctx.strokeStyle = wall.side === "bid" ? INK.bid : INK.ask;
      ctx.strokeRect(
        Math.round(x0) + 0.5,
        Math.round(top) + 0.5,
        Math.round(x1 - x0),
        Math.round(h),
      );
    }
  }

  private drawEvents(): void {
    const { ctx } = this;
    ctx.textAlign = "center";
    ctx.lineWidth = 3;
    ctx.lineJoin = "round";
    ctx.strokeStyle = INK.halo;
    for (const event of this.shownEvents()) {
      const kind = KIND_OF[event.type];
      const x = this.x(event.at_us / 1e3 + this.market.lagMs);
      const y = this.y(event.price);
      this.markers.push({ x, y, event });
      if (event.type === "LARGE_WALL" || event.type === "WALL_ENDED") continue; // outlined instead
      const small = kind === "addition" || kind === "withdrawal";
      ctx.font = `${small ? "" : "bold "}${small ? 11 : 14}px "IBM Plex Sans Condensed", sans-serif`;
      ctx.fillStyle = event.side === "bid" ? INK.bid : INK.ask;
      if (kind === "spoofing" || kind === "absorption") ctx.fillStyle = INK.strong;
      const { glyph } = EVENT_KINDS[kind];
      ctx.strokeText(glyph, x, y);
      ctx.fillText(glyph, x, y);
    }
    ctx.font = FONT;
  }

  /** The book now, beside the price axis. */
  private drawProfile(column: Column): void {
    const { ctx } = this;
    const { plotW, plotH } = this.layout;
    const { p0, p1 } = this.range;
    const rowsPerPixel = (p1 - p0) / column.bin / plotH;
    const count = Math.max(1, Math.ceil(rowsPerPixel));
    const bars: { y: number; bid: number; ask: number }[] = [];
    let largest = 0;
    const height = Math.max(1, 1 / rowsPerPixel);
    for (let y = 0; y < plotH; y += height) {
      const row = this.row(p1 - ((y + height / 2) / plotH) * (p1 - p0), column.bin);
      let bid = 0;
      let ask = 0;
      for (let i = 0; i < count; i++) {
        bid = Math.max(bid, cellAt(column, "bid", row - i)?.average ?? 0);
        ask = Math.max(ask, cellAt(column, "ask", row - i)?.average ?? 0);
      }
      largest = Math.max(largest, bid, ask);
      bars.push({ y, bid, ask });
    }
    if (largest === 0) return;
    const scale = (PROFILE_W - 6) / largest;
    for (const { y, bid, ask } of bars) {
      ctx.fillStyle = bid >= ask ? "#338ced" : "#e76624";
      const gap = height >= 4 ? 1 : 0;
      ctx.fillRect(plotW + 1, y, Math.max(bid, ask) * scale, height - gap);
    }
  }

  private stripValue(point: HistoryPoint): number | null {
    switch (this.settings.strip) {
      case "imbalance": return point.weighted_imbalance;
      case "ofi": return point.ofi_normalized;
      case "volatility": return point.realized_vol_bps;
      default: return null;
    } // prettier-ignore
  }

  private drawStrip(): void {
    const { ctx, settings } = this;
    const { plotW, stripTop, stripH } = this.layout;
    const { t0, t1 } = this.range;
    const top = stripTop + 16;
    const bottom = stripTop + stripH - 4;
    const title = {
      volume: "Traded volume: buys up, sells down",
      imbalance: "Weighted book imbalance",
      ofi: "Order flow imbalance, 10 s, normalized",
      volatility: "Realized volatility, 10 s, bps",
      none: "",
    }[settings.strip];
    const label = (value: string, y: number) => {
      ctx.textAlign = "left";
      ctx.fillStyle = INK.text;
      ctx.fillText(value, plotW + 6, y);
    };
    ctx.save();
    ctx.beginPath();
    ctx.rect(0, stripTop, plotW, stripH);
    ctx.clip();
    if (settings.strip === "volume") {
      const { groups, periodMs } = this.tradeGroups(4);
      const largest = Math.max(0, ...groups.map((g) => g.qty));
      const zero = (top + bottom) / 2;
      ctx.fillStyle = INK.rule;
      ctx.fillRect(0, Math.round(zero), plotW, 1);
      const w = Math.max(1, (periodMs / (t1 - t0)) * plotW - 1);
      for (const g of groups) {
        const h = (g.qty / largest) * ((bottom - top) / 2);
        ctx.fillStyle = g.side === "buy" ? "#338ced" : "#e76624";
        ctx.fillRect(this.x(g.time) - w / 2, g.side === "buy" ? zero - h : zero + 1, w, h);
      }
      ctx.restore();
      if (largest > 0) {
        label(quantity(largest), top + 2);
        label(quantity(largest), bottom - 3);
      }
    } else {
      const points = this.market.points.get();
      const shown: [number, number | null][] = [];
      for (let i = lowerBound(points, t0 * 1e3 - 2e6, (p) => p.ts_us); i < points.length; i++) {
        if (points[i]!.ts_us > t1 * 1e3) break;
        shown.push([points[i]!.ts_us / 1e3, this.stripValue(points[i]!)]);
      }
      const values = shown.flatMap(([, v]) => (v === null ? [] : [v]));
      const signed = settings.strip !== "volatility";
      const reach = niceCeil(Math.max(1e-9, ...values.map(Math.abs)));
      const [low, high] = signed ? [-reach, reach] : [0, reach];
      const y = (v: number) => bottom - ((v - low) / (high - low)) * (bottom - top);
      ctx.fillStyle = INK.rule;
      if (signed) ctx.fillRect(0, Math.round(y(0)), plotW, 1);
      ctx.beginPath();
      let previous = -Infinity;
      for (const [t, v] of shown) {
        if (v === null) continue;
        if (t - previous > 2_500)
          ctx.moveTo(this.x(t), y(v)); // no line across missing data
        else ctx.lineTo(this.x(t), y(v));
        previous = t;
      }
      ctx.strokeStyle = INK.strong;
      ctx.lineWidth = 1.25;
      ctx.stroke();
      ctx.restore();
      if (values.length > 0) {
        label(Number(high.toPrecision(3)).toString(), top + 2);
        label(Number(low.toPrecision(3)).toString().replace("-", "−"), bottom - 3);
      }
    }
    ctx.textAlign = "left";
    ctx.fillStyle = INK.text;
    ctx.fillText(title, 6, stripTop + 9);
  }

  /** A label on the price axis. */
  private tag(y: number, text: string, background: string, color: string): void {
    const { ctx } = this;
    const { plotW, plotH } = this.layout;
    if (y < 0 || y > plotH) return;
    const at = Math.min(plotH - 8, Math.max(8, y));
    ctx.fillStyle = background;
    ctx.fillRect(plotW + PROFILE_W + 1, at - 8, AXIS_W - 1, 16);
    ctx.fillStyle = color;
    ctx.textAlign = "left";
    ctx.fillText(text, plotW + PROFILE_W + 6, at + 0.5);
  }

  private drawPointer(): void {
    const { ctx, pointer } = this;
    const { plotW, plotH, stripH, height } = this.layout;
    if (!pointer || pointer.x > plotW || pointer.x < 0 || pointer.y > plotH + stripH) {
      this.callbacks.onHover(null);
      return;
    }
    const { x, y } = pointer;
    const { t0, t1, p0, p1 } = this.range;
    const time = t0 + (x / plotW) * (t1 - t0);
    const price = p1 - (y / plotH) * (p1 - p0);
    ctx.fillStyle = "rgba(232,235,239,0.45)";
    ctx.fillRect(Math.round(x), 0, 1, plotH + stripH);
    if (y <= plotH) {
      ctx.fillRect(0, Math.round(y), plotW + PROFILE_W, 1);
      this.tag(y, this.priceLabel(price), "#39414c", INK.strong);
    }
    ctx.fillStyle = "#39414c";
    ctx.fillRect(x - 30, height - AXIS_H + 2, 60, AXIS_H - 3);
    ctx.fillStyle = INK.strong;
    ctx.textAlign = "center";
    ctx.fillText(timeText(time), x, height - AXIS_H / 2);

    const column = this.level.covering(time);
    let near: { event: LiquidityEvent; distance: number } | null = null;
    for (const m of this.markers) {
      const distance = Math.hypot(m.x - x, m.y - y);
      if (distance < 12 && (!near || distance < near.distance)) near = { event: m.event, distance };
    }
    const bin = column?.bin ?? 0;
    const row = bin > 0 ? this.row(price, bin) : 0;
    this.callbacks.onHover({
      x,
      y,
      width: this.layout.width,
      time,
      lowest: row * bin,
      highest: (row + 1) * bin - this.tick,
      cell: column && y <= plotH ? rowAt(column, row) : null,
      covered: column !== null,
      quote: column && { bid: column.bestBid, ask: column.bestAsk },
      event: near?.event ?? null,
      strip: this.stripText(time),
    });
  }

  private stripText(time: number): string | null {
    const { strip } = this.settings;
    if (strip === "none") return null;
    if (strip === "volume") {
      const { groups, periodMs } = this.tradeGroups(4);
      const total = (side: TradeGroup["side"]) =>
        groups.find((g) => g.side === side && Math.abs(g.time - time) <= periodMs / 2)?.qty ?? 0;
      return `▲ ${quantity(total("buy"))}  ▼ ${quantity(total("sell"))}`;
    }
    const points = this.market.points.get();
    const point = points[lowerBound(points, time * 1e3 - 5e5, (p) => p.ts_us)];
    if (!point || Math.abs(point.ts_us / 1e3 - time) > 1_500) return null;
    const value = this.stripValue(point);
    return value === null ? null : value.toFixed(3).replace("-", "−");
  }
}
