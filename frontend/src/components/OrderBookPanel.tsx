import { useMemo } from "react";
import { price, quantity } from "../lib/format.ts";
import { useNow } from "../lib/useNow.ts";
import type { Market } from "../services/market.ts";
import { linkStatus } from "../services/status.ts";
import { useStore } from "../services/store.ts";
import type { OrderBook } from "../types/api.ts";
import { Panel } from "./ui.tsx";

export interface Row {
  price: number;
  qty: number;
  total: number;
}

export function cumulative(levels: OrderBook["bids"]): Row[] {
  let total = 0;
  return levels.map(([price, qty]) => ({ price, qty, total: (total += qty) }));
}

const COLUMNS = "grid grid-cols-[1.3fr_1fr_1fr] gap-x-2 px-2";

function Side(props: { side: "bid" | "ask"; rows: Row[]; largest: number; decimals: number }) {
  const { side, rows, largest } = props;
  // Asks are listed downwards to the best, so both best prices meet in the middle.
  const ordered = side === "ask" ? [...rows].reverse() : rows;
  return (
    <div
      role="rowgroup"
      aria-label={side === "bid" ? "Bids" : "Asks"}
      className={`flex min-h-0 flex-1 flex-col ${side === "ask" ? "justify-end" : ""}`}
    >
      {ordered.map((row) => (
        <div
          key={row.price}
          role="row"
          className={`relative ${COLUMNS} max-h-5 min-h-3.5 flex-1 items-center text-right leading-none`}
        >
          <div
            aria-hidden
            className={`absolute inset-y-px right-0 ${side === "bid" ? "bg-bid-fill/22" : "bg-ask-fill/22"}`}
            style={{ width: `${(100 * row.qty) / largest}%` }}
          />
          <span
            role="cell"
            className={`relative text-left ${side === "bid" ? "text-bid" : "text-ask"}`}
          >
            {price(row.price, props.decimals)}
          </span>
          <span role="cell" className="relative">
            {quantity(row.qty)}
          </span>
          <span role="cell" className="relative text-soft">
            {quantity(row.total)}
          </span>
        </div>
      ))}
    </div>
  );
}

export function OrderBookPanel({ market }: { market: Market }) {
  const book = useStore(market.book);
  const status = linkStatus(useStore(market.heard.orderbook), useNow());
  const [bids, asks] = useMemo(
    () => [cumulative(book?.bids ?? []), cumulative(book?.asks ?? [])],
    [book],
  );
  const largest = Math.max(...[...bids, ...asks].map((row) => row.qty));
  const { price_decimals: decimals } = market.info;
  const live = status.valid && bids[0] && asks[0];
  return (
    <Panel title="Order book" extra={<span className="text-faint">20 best levels</span>}>
      {live ? (
        <div
          role="table"
          aria-label="Order book"
          className="flex min-h-0 flex-1 flex-col overflow-y-auto py-0.5"
        >
          <div role="row" className={`${COLUMNS} shrink-0 text-right text-faint`}>
            <span role="columnheader" className="text-left">
              Price
            </span>
            <span role="columnheader">Quantity</span>
            <span role="columnheader">Total</span>
          </div>
          <Side side="ask" rows={asks} largest={largest} decimals={decimals} />
          <div className="my-0.5 flex shrink-0 justify-between border-y border-rule px-2 py-0.5">
            <span className="text-faint">Spread</span>
            <span>{price(asks[0]!.price - bids[0]!.price, decimals)}</span>
          </div>
          <Side side="bid" rows={bids} largest={largest} decimals={decimals} />
        </div>
      ) : (
        <p className="m-auto max-w-44 p-2 text-center text-soft">
          No valid order book. Prices return once it is rebuilt.
        </p>
      )}
    </Panel>
  );
}
