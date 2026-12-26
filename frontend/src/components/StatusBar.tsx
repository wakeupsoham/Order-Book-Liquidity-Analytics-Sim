import type { FrameStats } from "../heatmap/chart.ts";
import { signed } from "../lib/format.ts";
import { useNow } from "../lib/useNow.ts";
import type { Market } from "../services/market.ts";
import { useStore } from "../services/store.ts";

export function StatusBar({ market, frames }: { market: Market; frames: FrameStats | null }) {
  useNow(1_000);
  const lag = Math.round(market.lagMs);
  const missed = useStore(market.missed);
  return (
    <footer className="flex min-h-5 flex-wrap items-center gap-x-5 border-t border-rule bg-panel px-3 text-faint">
      <span>Session {market.info.session_id}</span>
      <span title="Exchange timestamp to local receipt. Includes any difference between the clocks, so it can be negative.">
        Exchange lag {signed(lag, `${lag} ms`).replace("+", "")}
      </span>
      {frames && (
        <span title="Time this page spends drawing the heat map, over the last 600 frames. Excludes the graphics card.">
          Draw {frames.p50.toFixed(1)} ms, 95% under {frames.p95.toFixed(1)} ms
        </span>
      )}
      {missed > 0 && (
        <span className="text-warn">▲ {missed} messages missed and fetched again</span>
      )}
      <span className="ml-auto">Quantities are totals at each price, not single orders</span>
    </footer>
  );
}
