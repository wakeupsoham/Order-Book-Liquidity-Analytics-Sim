import { price, quantity, time } from "../lib/format.ts";
import type { Market } from "../services/market.ts";
import { useStore } from "../services/store.ts";
import { Panel } from "./ui.tsx";

const SHOWN = 80;

export function TradesPanel({ market }: { market: Market }) {
  const trades = useStore(market.trades);
  const shown = trades.slice(-SHOWN).reverse();
  const largest = Math.max(...shown.map((t) => t.qty));
  return (
    <Panel title="Trades" extra={<span className="text-faint">by aggressor</span>}>
      <div className="min-h-0 flex-1 overflow-y-auto">
        <table className="w-full border-collapse text-right">
          <thead className="sticky top-0 z-10 bg-panel text-faint">
            <tr>
              <th className="px-2 text-left font-normal">Time</th>
              <th className="text-left font-normal">Side</th>
              <th className="font-normal">Price</th>
              <th className="px-2 font-normal">Quantity</th>
            </tr>
          </thead>
          <tbody>
            {shown.map((t) => {
              const buy = t.side === "buy";
              const share = (100 * Math.sqrt(t.qty / largest)).toFixed(1);
              const fill = `color-mix(in srgb, var(--color-${buy ? "bid" : "ask"}-fill) 28%, transparent)`;
              return (
                <tr key={t.id}>
                  <td className="px-2 text-left text-soft">{time(t.ts_us / 1e3, 1)}</td>
                  <td className={`text-left ${buy ? "text-bid" : "text-ask"}`}>
                    {buy ? "▲ Buy" : "▼ Sell"}
                  </td>
                  <td className={buy ? "text-bid" : "text-ask"}>
                    {price(t.price, market.info.price_decimals)}
                  </td>
                  <td
                    className="px-2"
                    style={{
                      background: `linear-gradient(to left, ${fill} ${share}%, transparent ${share}%)`,
                    }}
                  >
                    {quantity(t.qty)}
                  </td>
                </tr>
              );
            })}
          </tbody>
        </table>
        {shown.length === 0 && <p className="p-2 text-soft">No trades yet.</p>}
      </div>
    </Panel>
  );
}
