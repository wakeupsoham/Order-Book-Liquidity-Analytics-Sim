import { duration, NONE, orNone, price, time } from "../lib/format.ts";
import { useNow } from "../lib/useNow.ts";
import type { Market } from "../services/market.ts";
import { type LinkStatus, linkStatus } from "../services/status.ts";
import { useStore } from "../services/store.ts";

const STATES: Record<LinkStatus["state"], { icon: string; color: string; help: string }> = {
  LIVE: { icon: "●", color: "text-good", help: "The book matches the exchange's update sequence." },
  CONNECTING: { icon: "○", color: "text-warn", help: "Connecting." },
  BUFFERING: { icon: "○", color: "text-warn", help: "Collecting updates before a snapshot." },
  SYNCING: { icon: "○", color: "text-warn", help: "Joining the snapshot to the updates." },
  RESYNCING: { icon: "↻", color: "text-warn", help: "An update was lost. Rebuilding the book." },
  STALE: { icon: "▲", color: "text-warn", help: "The exchange has gone quiet." },
  ERROR: { icon: "✕", color: "text-bad", help: "The book cannot be rebuilt. Trying again." },
  DISCONNECTED: { icon: "✕", color: "text-bad", help: "This page has lost the server." },
};

function Field(props: { name: string; children: React.ReactNode }) {
  return (
    <div className="flex items-baseline gap-1.5 whitespace-nowrap">
      <dt className="text-faint">{props.name}</dt>
      <dd>{props.children}</dd>
    </div>
  );
}

export function Header(props: {
  market: Market;
  symbols: readonly string[];
  onSymbol: (symbol: string) => void;
}) {
  const { market } = props;
  const now = useNow();
  const heard = useStore(market.heard.orderbook);
  const book = useStore(market.book);
  const problem = useStore(market.problem);
  const status = linkStatus(heard, now);
  const { icon, color, help } = STATES[status.state];
  const best =
    status.valid && book?.bids[0] && book.asks[0] ? [book.bids[0][0], book.asks[0][0]] : null;
  const updated = book?.exchange_ts_us ?? null;
  return (
    <header className="flex min-h-10 flex-wrap items-center gap-x-5 gap-y-1 border-b border-rule bg-panel px-3 py-1">
      <h1 className="text-[13px] font-semibold">Order Book &amp; Liquidity</h1>
      <label className="flex items-center gap-1.5 text-faint">
        <span className="capitalize">{market.info.venue}</span>
        <select
          aria-label="Symbol"
          value={market.symbol}
          onChange={(e) => props.onSymbol(e.target.value)}
          className="h-6 cursor-pointer bg-raised px-1.5 text-[13px] font-semibold text-ink"
        >
          {props.symbols.map((s) => (
            <option key={s}>{s}</option>
          ))}
        </select>
      </label>
      <output
        aria-label="Mid price"
        className="min-w-24 text-[20px] leading-none font-semibold [font-variant-numeric:proportional-nums]"
      >
        {best ? price((best[0]! + best[1]!) / 2, market.info.price_decimals + 1) : NONE}
      </output>
      <dl className="flex flex-wrap items-baseline gap-x-4">
        <Field name="Connection">
          <span role="status" title={help} className={`font-semibold ${color}`}>
            {icon} {status.state}
          </span>
        </Field>
        <Field name="Book">
          <span className={status.valid ? "" : "font-semibold text-warn"}>
            {status.valid ? "valid" : "not valid"}
          </span>
        </Field>
        <Field name="Last update">{orNone(updated, (us) => time(us / 1e3, 1))}</Field>
        <Field name="Age">
          <span className="inline-block min-w-12">{orNone(status.ageMs, duration)}</span>
        </Field>
      </dl>
      {problem && (
        <p role="alert" className="min-w-0 truncate text-warn" title={problem}>
          ▲ {problem}
        </p>
      )}
    </header>
  );
}
