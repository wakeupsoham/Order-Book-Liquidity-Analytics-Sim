import type {
  Analytics,
  Config,
  History,
  HistoryPoint,
  LiquidityEvent,
  LiquidityEvents,
  Trade,
  Trades,
} from "../types/api.ts";

const TIMEOUT_MS = 10_000;

async function get(path: string): Promise<Response> {
  const response = await fetch(path, { signal: AbortSignal.timeout(TIMEOUT_MS) });
  if (!response.ok) throw new Error(`${path}: HTTP ${response.status}`);
  return response;
}

// The backend's tests check every response against the schemas these types are
// generated from, so they are not checked again here.
async function getJson<T>(path: string): Promise<T> {
  return (await (await get(path)).json()) as T;
}

export const fetchConfig = (): Promise<Config> => getJson("/api/config");

export async function fetchHeatmap(symbol: string, limit: number): Promise<ArrayBuffer> {
  return (await get(`/api/heatmap?symbol=${symbol}&limit=${limit}`)).arrayBuffer();
}

export async function fetchTrades(symbol: string): Promise<Trade[]> {
  return (await getJson<Trades>(`/api/trades/recent?symbol=${symbol}&limit=10000`)).trades;
}

export async function fetchHistory(symbol: string): Promise<HistoryPoint[]> {
  return (await getJson<History>(`/api/analytics/history?symbol=${symbol}&limit=900`)).points;
}

/** Events of every detector. Asked for separately, because single-level events
 *  are so many that they would crowd out the others. */
export async function fetchEvents(symbol: string): Promise<LiquidityEvent[]> {
  const { metrics } = await getJson<Analytics>(`/api/analytics/current?symbol=${symbol}`);
  const buckets = new Set(metrics.detectors.map((d) => d.bucket_ticks));
  const parts = await Promise.all(
    [...buckets].map((bucket) =>
      getJson<LiquidityEvents>(
        `/api/liquidity/events?symbol=${symbol}&bucket_ticks=${bucket}&limit=5000`,
      ),
    ),
  );
  return parts.flatMap((p) => p.events).sort((a, b) => a.id - b.id);
}

export function streamUrl(channel: string, symbol: string): string {
  const { protocol, host } = window.location;
  return `${protocol === "https:" ? "wss" : "ws"}://${host}/ws/${channel}?symbol=${symbol}`;
}
