import { type Ref, useEffect, useImperativeHandle, useMemo, useRef, useState } from "react";
import {
  type ChartSettings,
  type FrameStats,
  HeatmapChart,
  type Hover,
  type Strip,
} from "../heatmap/chart.ts";
import { colorTable, type Curve, cssColor, EMPTY, intensity, NO_DATA } from "../heatmap/colors.ts";
import type { View } from "../heatmap/view.ts";
import { EVENT_NAMES } from "../lib/events.ts";
import { duration, price, quantity, signed, time } from "../lib/format.ts";
import type { Settings } from "../lib/settings.ts";
import { useNow } from "../lib/useNow.ts";
import type { Market } from "../services/market.ts";
import { linkStatus } from "../services/status.ts";
import { useStore } from "../services/store.ts";
import { detail } from "./EventsPanel.tsx";
import { Choice, Select, Toggle } from "./ui.tsx";

const SPANS = [
  { value: 60_000, text: "1m" },
  { value: 300_000, text: "5m" },
  { value: 900_000, text: "15m" },
];
const DEPTHS = [5, 10, 25, 50].map((value) => ({ value, text: `±${value}` }));
const STRIPS: { value: Strip; text: string }[] = [
  { value: "volume", text: "Traded volume" },
  { value: "imbalance", text: "Book imbalance" },
  { value: "ofi", text: "Order flow imbalance" },
  { value: "volatility", text: "Volatility" },
  { value: "none", text: "Nothing" },
];

function Legend({ settings, max }: { settings: Settings; max: number }) {
  const { palette, curve } = settings;
  const gradient = useMemo(() => {
    const table = colorTable(palette);
    return (side: "bid" | "ask") =>
      `linear-gradient(to right, ${Array.from({ length: 17 }, (_, i) =>
        cssColor(table, side, intensity(i / 16, 1, curve)),
      ).join(",")})`;
  }, [palette, curve]);
  const sides = palette === "sides" ? (["bid", "ask"] as const) : (["bid"] as const);
  return (
    <div className="ml-auto flex items-center gap-2 text-faint">
      <span className="flex items-center gap-1">
        <span className="size-2.5 border border-rule" style={{ background: NO_DATA }} /> no data
      </span>
      {sides.map((side) => (
        <span key={side} className="flex items-center gap-1">
          {palette === "sides" ? `${side}s` : "quantity"} 0
          <span
            className="h-2.5 w-16 border border-rule"
            style={{ background: max > 0 ? gradient(side) : EMPTY }}
          />
          {max > 0 ? `${quantity(max)}+` : ""}
        </span>
      ))}
    </div>
  );
}

function Tooltip(props: { hover: Hover; market: Market; settings: Settings }) {
  const { hover, market, settings } = props;
  const decimals = market.info.price_decimals;
  const { cell, quote, event } = hover;
  const mid = quote ? (quote.bid + quote.ask) / 2 : null;
  const row = (name: string, value: string, className = "") => (
    <>
      <dt className="text-faint">{name}</dt>
      <dd className={`text-right ${className}`}>{value}</dd>
    </>
  );
  const distance = mid === null ? 0 : ((hover.lowest + hover.highest) / 2 / mid - 1) * 1e4;
  return (
    <div
      role="tooltip"
      className="pointer-events-none absolute z-20 w-52 border border-rule bg-panel/95 px-2 py-1"
      style={{
        left: hover.x > hover.width - 420 ? hover.x - 222 : hover.x + 14,
        top: Math.max(4, hover.y - 60),
      }}
    >
      <dl className="grid grid-cols-[auto_1fr] gap-x-3">
        {row("Time", time(hover.time, 1))}
        {hover.covered ? (
          <>
            {row(
              "Price",
              hover.highest - hover.lowest < 10 ** -decimals / 2
                ? price(hover.lowest, decimals)
                : `${price(hover.lowest, decimals)} – ${price(hover.highest, decimals)}`,
            )}
            {row("From mid", `${signed(distance, distance.toFixed(1))} bps`)}
            {cell
              ? row(
                  cell.peak === 0 ? "Displayed" : cell.side === "bid" ? "Bids" : "Asks",
                  quantity(cell.average),
                  cell.peak === 0 ? "" : cell.side === "bid" ? "text-bid" : "text-ask",
                )
              : row("Displayed", "not known")}
            {cell && cell.peak > 0 && row("Largest", quantity(cell.peak))}
            {quote && row("Best bid", price(quote.bid, decimals))}
            {quote && row("Best ask", price(quote.ask, decimals))}
            {quote && row("Spread", price(quote.ask - quote.bid, decimals))}
          </>
        ) : (
          row("Book", "no valid data")
        )}
        {hover.strip !== null && row(settings.strip === "volume" ? "Traded" : "Below", hover.strip)}
      </dl>
      {event && (
        <p className="mt-1 border-t border-rule pt-1">
          <span className="font-semibold">{EVENT_NAMES[event.type]}</span>, {event.side}{" "}
          {price(event.price, decimals)}, {quantity(event.qty)}
          <span className="block text-soft">{detail(event, decimals)}</span>
        </p>
      )}
    </div>
  );
}

export interface HeatmapHandle {
  focus(timeMs: number, price: number): void;
}

export function HeatmapPanel(props: {
  market: Market;
  bucket: number | null;
  settings: Settings;
  onSettings: (change: Partial<Settings>) => void;
  onStats: (stats: FrameStats) => void;
  ref: Ref<HeatmapHandle>;
}) {
  const { market, bucket, settings, onSettings, onStats, ref } = props;
  const host = useRef<HTMLDivElement>(null);
  const chart = useRef<HeatmapChart | null>(null);
  const [view, setView] = useState<View>({
    spanMs: settings.spanMs,
    halfBps: settings.halfBps,
    end: null,
    centre: null,
  });
  const [hover, setHover] = useState<Hover | null>(null);
  const [max, setMax] = useState(0);
  const [failure, setFailure] = useState<string | null>(null);
  const status = linkStatus(useStore(market.heard.heatmap), useNow());

  const chartSettings = useMemo<ChartSettings>(() => ({ ...settings, bucket }), [settings, bucket]);
  const initial = useRef({ market, chartSettings, view });

  useEffect(() => {
    const { market, chartSettings, view } = initial.current;
    const created = new HeatmapChart(host.current!, market, chartSettings, view, {
      onHover: setHover,
      onView: setView,
      onScale: setMax,
      onStats,
      onError: setFailure,
    });
    chart.current = created;
    return () => {
      created.destroy();
      chart.current = null;
    };
  }, [onStats]);
  useEffect(() => chart.current?.setMarket(market), [market]);
  useEffect(() => chart.current?.setSettings(chartSettings), [chartSettings]);
  useImperativeHandle(ref, () => ({
    focus: (timeMs, price) => chart.current?.focus(timeMs, price),
  }));

  const change = (changes: Partial<View>) => {
    const next = { ...view, ...changes };
    setView(next);
    chart.current?.setView(next);
  };
  const following = view.end === null && view.centre === null;
  return (
    <section aria-label="Liquidity heat map" className="flex min-h-0 min-w-0 flex-col bg-panel">
      <div className="flex min-h-7 shrink-0 flex-wrap items-center gap-x-3 gap-y-1 border-b border-rule px-2 py-0.5">
        <Choice
          label="Time shown"
          value={view.spanMs}
          options={SPANS}
          onChange={(spanMs) => {
            change({ spanMs });
            onSettings({ spanMs });
          }}
        />
        <div className="flex items-center">
          <Choice
            label="Depth shown, in basis points"
            value={view.halfBps}
            options={DEPTHS}
            onChange={(halfBps) => {
              change({ halfBps });
              onSettings({ halfBps });
            }}
          />
          <span className="text-faint">bps</span>
        </div>
        <button
          type="button"
          onClick={() => chart.current?.goLive()}
          disabled={following}
          className="h-5 cursor-pointer bg-bid-fill px-2 font-semibold text-page disabled:cursor-default disabled:bg-transparent disabled:px-0 disabled:font-normal disabled:text-faint"
        >
          {following ? "Following the market" : "Return to live"}
        </button>
        <Select
          label="Colours"
          value={settings.palette}
          options={[
            { value: "sides", text: "Bids and asks" },
            { value: "thermal", text: "Quantity only" },
          ]}
          onChange={(palette) => onSettings({ palette })}
        />
        <Select<Curve>
          label="Scale"
          value={settings.curve}
          options={[
            { value: "linear", text: "Linear" },
            { value: "sqrt", text: "Square root" },
            { value: "log", text: "Logarithmic" },
          ]}
          onChange={(curve) => onSettings({ curve })}
        />
        <Select
          label="Brightest at"
          value={String(settings.saturation)}
          options={[
            { value: "0.95", text: "top 5%" },
            { value: "0.99", text: "top 1%" },
            { value: "0.999", text: "top 0.1%" },
          ]}
          onChange={(saturation) => onSettings({ saturation: Number(saturation) })}
        />
        <Select
          label="Size"
          value={settings.measure}
          options={[
            { value: "average", text: "Average" },
            { value: "peak", text: "Largest" },
          ]}
          onChange={(measure) => onSettings({ measure })}
        />
        <Select
          label="Below"
          value={settings.strip}
          options={STRIPS}
          onChange={(strip) => onSettings({ strip })}
        />
        <div className="flex gap-1">
          <Toggle
            text="Quotes"
            on={settings.quotes}
            onChange={(quotes) => onSettings({ quotes })}
          />
          <Toggle
            text="Trades"
            on={settings.trades}
            onChange={(trades) => onSettings({ trades })}
          />
          <Toggle
            text="Events"
            on={settings.events}
            onChange={(events) => onSettings({ events })}
          />
        </div>
        <Legend settings={settings} max={max} />
      </div>
      <div className="relative min-h-0 flex-1 overflow-hidden">
        <div
          ref={host}
          role="application"
          aria-label="Heat map of displayed quantity by time and price. Arrow keys move, plus and minus zoom time, with Shift price. Home returns to live."
          tabIndex={0}
          onKeyDown={(e) => {
            if (chart.current?.key(e.key, e.shiftKey)) e.preventDefault();
          }}
          className="absolute inset-0 cursor-crosshair"
        />
        {hover && <Tooltip hover={hover} market={market} settings={settings} />}
        {!status.valid && !failure && (
          <p
            role="status"
            className="pointer-events-none absolute top-3 left-3 border border-warn bg-panel px-3 py-1.5 font-semibold text-warn"
          >
            ▲ {status.state}: not live
            {status.ageMs !== null && `. Last update ${duration(status.ageMs)} ago`}
          </p>
        )}
        {failure && (
          <p role="alert" className="absolute inset-0 grid place-items-center bg-page p-4 text-bad">
            ✕ {failure}
          </p>
        )}
      </div>
    </section>
  );
}
