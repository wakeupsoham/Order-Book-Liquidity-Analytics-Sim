import { useEffect, useMemo, useRef, useState } from "react";
import { AnalyticsPanel } from "./components/AnalyticsPanel.tsx";
import { EventsPanel } from "./components/EventsPanel.tsx";
import { Header } from "./components/Header.tsx";
import { type HeatmapHandle, HeatmapPanel } from "./components/HeatmapPanel.tsx";
import { OrderBookPanel } from "./components/OrderBookPanel.tsx";
import { StatusBar } from "./components/StatusBar.tsx";
import { TradesPanel } from "./components/TradesPanel.tsx";
import type { FrameStats } from "./heatmap/chart.ts";
import { useSettings } from "./lib/settings.ts";
import { fetchConfig } from "./services/api.ts";
import { Market } from "./services/market.ts";
import { useStore } from "./services/store.ts";
import type { Config } from "./types/api.ts";

const RETRY_MS = 2_000;

function Dashboard(props: { market: Market; config: Config; onSymbol: (symbol: string) => void }) {
  const { market, config } = props;
  const [settings, change] = useSettings();
  const [frames, setFrames] = useState<FrameStats | null>(null);
  const heatmap = useRef<HeatmapHandle>(null);
  const analytics = useStore(market.analytics);
  const widths = analytics?.metrics.detectors.map((d) => d.bucket_ticks) ?? [];
  // On some symbols a bucket is one tick, so both views are the same.
  const bucket =
    widths.length === 0 ? null : settings.detector === "bucket" ? Math.max(...widths) : 1;
  return (
    <div className="flex min-h-dvh flex-col lg:h-dvh">
      <Header
        market={market}
        symbols={config.symbols.map((s) => s.symbol)}
        onSymbol={props.onSymbol}
      />
      <main className="grid min-h-0 flex-1 gap-px bg-rule max-lg:grid-cols-[minmax(0,1fr)] lg:grid-cols-[225px_minmax(0,1.1fr)_minmax(0,1fr)_250px] lg:grid-rows-[minmax(0,1fr)_252px]">
        <div className="grid min-h-0 min-w-0 max-lg:h-[560px] lg:col-span-3">
          <HeatmapPanel
            ref={heatmap}
            market={market}
            bucket={bucket}
            settings={settings}
            onSettings={change}
            onStats={setFrames}
          />
        </div>
        <div className="grid min-h-0 min-w-0 max-lg:h-[640px] lg:col-start-4 lg:row-span-2 lg:row-start-1">
          <OrderBookPanel market={market} />
        </div>
        <div className="grid min-h-0 min-w-0 max-lg:h-[320px]">
          <TradesPanel market={market} />
        </div>
        <div className="grid min-h-0 min-w-0">
          <AnalyticsPanel market={market} />
        </div>
        <div className="grid min-h-0 min-w-0 max-lg:h-[420px]">
          <EventsPanel
            market={market}
            bucket={bucket}
            settings={settings}
            onSettings={change}
            onSelect={(e) => heatmap.current?.focus(e.at_us / 1e3 + market.lagMs, e.price)}
          />
        </div>
      </main>
      <StatusBar market={market} frames={frames} />
    </div>
  );
}

function symbolFromUrl(): string | null {
  return new URLSearchParams(window.location.search).get("symbol")?.toUpperCase() ?? null;
}

export function App() {
  const [config, setConfig] = useState<Config | null>(null);
  const [failure, setFailure] = useState<string | null>(null);
  const [wanted, setWanted] = useState(symbolFromUrl);
  const [market, setMarket] = useState<Market | null>(null);

  useEffect(() => {
    let timer: ReturnType<typeof setTimeout> | undefined;
    let ended = false;
    const load = () => {
      fetchConfig().then(
        (loaded) => {
          if (!ended) setConfig(loaded);
        },
        (error: unknown) => {
          if (ended) return;
          setFailure(error instanceof Error ? error.message : String(error));
          timer = setTimeout(load, RETRY_MS);
        },
      );
    };
    load();
    return () => {
      ended = true;
      clearTimeout(timer);
    };
  }, []);

  const info = useMemo(
    () => config?.symbols.find((s) => s.symbol === wanted) ?? config?.symbols[0] ?? null,
    [config, wanted],
  );
  useEffect(() => {
    if (!config || !info) return;
    const created = new Market(config, info);
    // eslint-disable-next-line react-hooks/set-state-in-effect -- owns connections
    setMarket(created);
    document.title = `${info.symbol} liquidity`;
    return () => created.stop();
  }, [config, info]);

  const choose = (symbol: string) => {
    window.history.replaceState(null, "", `?symbol=${symbol}`);
    setWanted(symbol);
  };
  if (!config || !market) {
    return (
      <p role="status" className="grid min-h-dvh place-items-center text-soft">
        {failure ? `The server is not answering. Trying again. (${failure})` : "Connecting…"}
      </p>
    );
  }
  return <Dashboard market={market} config={config} onSymbol={choose} />;
}
