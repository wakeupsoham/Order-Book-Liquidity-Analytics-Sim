import type { ReactNode } from "react";
import { NONE, orNone, price, quantity, signed } from "../lib/format.ts";
import { useNow } from "../lib/useNow.ts";
import type { Market } from "../services/market.ts";
import { linkStatus } from "../services/status.ts";
import { useStore } from "../services/store.ts";
import type { Config, WindowMetrics } from "../types/api.ts";
import { Panel } from "./ui.tsx";

const ratio = (v: number) => signed(v, v.toFixed(2));
const windowName = (s: number) => (s < 60 ? `${s} s` : `${s / 60} min`);

/** A value from −1 to +1 as a bar from the centre. */
function Balance({ value }: { value: number | null }) {
  if (value === null) return <span className="text-faint">{NONE}</span>;
  const half = Math.min(1, Math.abs(value)) * 50;
  return (
    <span className="flex items-center justify-end gap-2">
      <span aria-hidden className="relative h-2 w-10 bg-raised min-[1440px]:w-20">
        <span
          className={`absolute inset-y-0 ${value > 0 ? "bg-bid-fill" : "bg-ask-fill"}`}
          style={{ width: `${half}%`, left: `${value > 0 ? 50 : 50 - half}%` }}
        />
        <span className="absolute inset-y-[-1px] left-1/2 w-px bg-soft" />
      </span>
      <span className="w-9">{ratio(value)}</span>
    </span>
  );
}

function Line(props: { name: string; help?: string; children: ReactNode }) {
  return (
    <tr>
      <th
        scope="row"
        title={props.help}
        className="pr-2 text-left font-normal whitespace-nowrap text-soft"
      >
        {props.name}
      </th>
      <td className="text-right whitespace-nowrap">{props.children}</td>
    </tr>
  );
}

function imbalanceLevels(config: Config, count: number): string[] {
  const metrics = config.analytics.metrics as { imbalance_levels?: number[] } | undefined;
  const levels = metrics?.imbalance_levels ?? [];
  return Array.from({ length: count }, (_, i) => `Imbalance ${levels[i] ?? "?"}`);
}

function FlowTable({ windows }: { windows: WindowMetrics[] }) {
  const row = (name: string, help: string, show: (w: WindowMetrics) => ReactNode) => (
    <tr>
      <th
        scope="row"
        title={help}
        className="pr-2 text-left font-normal whitespace-nowrap text-soft"
      >
        {name}
      </th>
      {windows.map((w) => (
        <td key={w.window_s} className="pl-2 text-right whitespace-nowrap">
          {show(w)}
        </td>
      ))}
    </tr>
  );
  return (
    <table className="h-fit w-full border-collapse">
      <thead className="text-faint">
        <tr>
          <th className="text-left font-normal">Flow, last</th>
          {windows.map((w) => (
            <th key={w.window_s} className="pl-2 text-right font-normal">
              {windowName(w.window_s)}
            </th>
          ))}
        </tr>
      </thead>
      <tbody>
        {row("Aggressive buys", "Volume bought by takers.", (w) => (
          <span className="text-bid">{quantity(w.buy_qty)}</span>
        ))}
        {row("Aggressive sells", "Volume sold by takers.", (w) => (
          <span className="text-ask">{quantity(w.sell_qty)}</span>
        ))}
        {row("Trade imbalance", "(buys − sells) / (buys + sells)", (w) =>
          orNone(w.trade_imbalance, ratio),
        )}
        {row(
          "OFI (order flow)",
          "Order flow imbalance: how the best quotes changed. Not the same as book imbalance.",
          (w) => signed(w.ofi, `${w.ofi < 0 ? "-" : ""}${quantity(Math.abs(w.ofi))}`),
        )}
        {row("Trades", "Number of aggregate trades.", (w) =>
          (w.buy_count + w.sell_count).toLocaleString("en-US"),
        )}
        {row("Large trades", "At least 10 times the average size.", (w) => w.large_count)}
        {row("Average size", "Mean trade quantity.", (w) => orNone(w.mean_trade_qty, quantity))}
        {row("Volatility, bps", "Realized, over the window. Not annualized.", (w) =>
          orNone(w.realized_vol_bps, (v) => v.toFixed(2)),
        )}
        {row("Mean spread, bps", "Average over the window.", (w) =>
          orNone(w.spread_bps_mean, (v) => v.toFixed(3)),
        )}
        {row(
          "Time covered",
          "Share of the window with a valid book.",
          (w) => `${Math.round(w.coverage * 100)}%`,
        )}
      </tbody>
    </table>
  );
}

export function AnalyticsPanel({ market }: { market: Market }) {
  const message = useStore(market.analytics);
  const status = linkStatus(useStore(market.heard.analytics), useNow());
  const book = status.valid ? message?.metrics.book : null;
  if (!message || !book) {
    return (
      <Panel title="Analytics">
        <p className="m-auto p-2 text-center text-soft">No valid order book to measure.</p>
      </Panel>
    );
  }
  const { bid_concentration: bidHhi, ask_concentration: askHhi, windows } = message.metrics;
  const decimals = market.info.price_decimals;
  const names = imbalanceLevels(market.config, book.imbalance.length);
  const deepest = Math.max(...book.bands.flatMap((b) => [b.bid_qty, b.ask_qty]));
  return (
    <Panel title="Analytics">
      <div className="grid min-h-0 flex-1 grid-cols-1 content-start gap-x-4 gap-y-2 overflow-y-auto px-2 py-1 sm:grid-cols-[minmax(0,1fr)_auto]">
        <div className="flex flex-col gap-2">
          <table className="w-full border-collapse">
            <tbody>
              <Line name="Mid">{price(book.mid, decimals + 1)}</Line>
              <Line name="Spread">
                {price(book.spread, decimals)}{" "}
                <span className="text-soft">{book.spread_bps.toFixed(3)} bps</span>
              </Line>
              <Line name="Microprice" help="Mid shifted towards the side with less size.">
                {price(book.microprice, decimals + 1)}{" "}
                <span className="text-soft">
                  {signed(
                    book.microprice_minus_mid,
                    book.microprice_minus_mid.toFixed(decimals + 2),
                  )}
                </span>
              </Line>
              {book.imbalance.map((value, i) => (
                <Line
                  key={names[i]}
                  name={names[i]!}
                  help="(bids − asks) / (bids + asks) over this many best levels. Positive: more displayed bids."
                >
                  <Balance value={value} />
                </Line>
              ))}
              <Line name="Weighted" help="Imbalance in which nearer levels count for more.">
                <Balance value={book.weighted_imbalance} />
              </Line>
              <Line name="Concentration" help="Bids / asks. 1 means all liquidity is at one price.">
                <span className="text-bid">{orNone(bidHhi, (c) => c.hhi.toFixed(3))}</span>{" "}
                <span className="text-ask">{orNone(askHhi, (c) => c.hhi.toFixed(3))}</span>
              </Line>
            </tbody>
          </table>
          <table className="w-full border-collapse">
            <thead className="text-faint">
              <tr>
                <th className="text-left font-normal">Bid liquidity</th>
                <th className="font-normal">within</th>
                <th className="text-right font-normal">Ask liquidity</th>
              </tr>
            </thead>
            <tbody>
              {book.bands.map((b) => (
                <tr
                  key={b.bps}
                  title={b.complete ? undefined : "At least: the book is not known this far."}
                >
                  <td className="relative w-2/5 text-left">
                    <span
                      aria-hidden
                      className="absolute inset-y-px right-0 bg-bid-fill/25"
                      style={{ width: `${(100 * b.bid_qty) / deepest}%` }}
                    />
                    <span className="relative">
                      {b.complete ? "" : "≥ "}
                      {quantity(b.bid_qty)}
                    </span>
                  </td>
                  <td className="text-center whitespace-nowrap text-soft">{b.bps} bps</td>
                  <td className="relative w-2/5 text-right">
                    <span
                      aria-hidden
                      className="absolute inset-y-px left-0 bg-ask-fill/25"
                      style={{ width: `${(100 * b.ask_qty) / deepest}%` }}
                    />
                    <span className="relative">
                      {b.complete ? "" : "≥ "}
                      {quantity(b.ask_qty)}
                    </span>
                  </td>
                </tr>
              ))}
            </tbody>
          </table>
        </div>
        <FlowTable windows={windows} />
      </div>
    </Panel>
  );
}
