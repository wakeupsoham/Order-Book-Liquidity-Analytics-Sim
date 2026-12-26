/** Everything shown about one symbol, kept current from the server. */

import { decodeColumns, type Column } from "../heatmap/column.ts";
import { HeatmapHistory } from "../heatmap/history.ts";
import type {
  Analytics,
  Config,
  Error as ErrorMessage,
  Gap,
  Heartbeat,
  HistoryPoint,
  LiquidityEvent,
  LiquidityEvents,
  OrderBook,
  SymbolConfig,
  Trade,
  Trades,
} from "../types/api.ts";
import { fetchEvents, fetchHeatmap, fetchHistory, fetchTrades, streamUrl } from "./api.ts";
import { Backfill } from "./backfill.ts";
import { LagEstimate } from "./lag.ts";
import type { Heard } from "./status.ts";
import { Store } from "./store.ts";
import { Stream } from "./stream.ts";

export type Channel = "orderbook" | "analytics" | "trades" | "liquidity-events" | "heatmap";
type Message = OrderBook | Analytics | Trades | LiquidityEvents | Heartbeat | Gap | ErrorMessage;

export const HEATMAP_MS = 15 * 60_000;
const MAX_TRADES = 20_000;
const MAX_EVENTS = 20_000;
const MAX_POINTS = 3_600;

/** Append items newer than the last one, keeping at most `limit`. */
export function appendNewer<T>(
  items: readonly T[],
  added: readonly T[],
  key: (item: T) => number,
  limit: number,
): readonly T[] {
  const last = items.length > 0 ? key(items.at(-1)!) : -Infinity;
  const newer = added.filter((item) => key(item) > last);
  if (newer.length === 0) return items;
  return [...items, ...newer].slice(-limit);
}

export function historyPoint(message: Analytics): HistoryPoint {
  const { book, windows } = message.metrics;
  const flow = windows.reduce((a, b) => (b.window_s < a.window_s ? b : a));
  return {
    ts_us: message.server_ts_us,
    state: message.state,
    mid: book?.mid ?? null,
    spread_bps: book?.spread_bps ?? null,
    microprice: book?.microprice ?? null,
    imbalance: book?.imbalance ?? null,
    weighted_imbalance: book?.weighted_imbalance ?? null,
    realized_vol_bps: flow.realized_vol_bps,
    buy_qty: flow.buy_qty,
    sell_qty: flow.sell_qty,
    ofi: flow.ofi,
    ofi_normalized: flow.ofi_normalized,
  };
}

export class Market {
  readonly symbol: string;
  readonly info: SymbolConfig;
  readonly config: Config;

  readonly book = new Store<OrderBook | null>(null);
  readonly analytics = new Store<Analytics | null>(null);
  readonly trades = new Store<readonly Trade[]>([]);
  readonly events = new Store<readonly LiquidityEvent[]>([]);
  readonly points = new Store<readonly HistoryPoint[]>([]);
  readonly heatmap: HeatmapHistory;
  /** Increases whenever `heatmap` changes. */
  readonly heatmapRevision = new Store(0);

  /** The last status on each channel. */
  readonly heard: Record<Channel, Store<Heard | null>> = {
    orderbook: new Store<Heard | null>(null),
    analytics: new Store<Heard | null>(null),
    trades: new Store<Heard | null>(null),
    "liquidity-events": new Store<Heard | null>(null),
    heatmap: new Store<Heard | null>(null),
  };
  /** Messages the server says it dropped because this page fell behind. */
  readonly missed = new Store(0);
  readonly problem = new Store<string | null>(null);

  private readonly lag = new LagEstimate();
  private clockOffset: number | null = null;
  private readonly streams: Stream[];
  private readonly backfills: Backfill<never>[];

  constructor(config: Config, info: SymbolConfig) {
    this.config = config;
    this.info = info;
    this.symbol = info.symbol;
    const columnMs = Number(config.heatmap.column_ms);
    this.heatmap = new HeatmapHistory(HEATMAP_MS, columnMs);

    const columns = new Backfill<Column>({
      fetchHistory: async () => {
        const newest = this.heatmap.levels[0]!.newest;
        const missing = newest ? this.now() - newest.end : HEATMAP_MS;
        const limit = Math.ceil(Math.min(missing, HEATMAP_MS) / columnMs) + 40;
        return decodeColumns(await fetchHeatmap(info.symbol, Math.min(limit, 5000)));
      },
      onHistory: (items) => this.addColumns(items),
      onLive: (items) => this.addColumns(items),
      onError: this.report,
    });
    const trades = new Backfill<Trade>({
      fetchHistory: () => fetchTrades(info.symbol),
      onHistory: (items) => {
        const first = items[0]?.id ?? Infinity;
        const older = this.trades.get().filter((t) => t.id < first);
        this.trades.set([...older, ...items].slice(-MAX_TRADES));
      },
      onLive: (items) =>
        this.trades.set(appendNewer(this.trades.get(), items, (t) => t.id, MAX_TRADES)),
      onError: this.report,
    });
    const events = new Backfill<LiquidityEvent>({
      fetchHistory: () => fetchEvents(info.symbol),
      // Replaced, not joined: event IDs start again when the server does.
      onHistory: (items) => this.events.set(items.slice(-MAX_EVENTS)),
      onLive: (items) =>
        this.events.set(appendNewer(this.events.get(), items, (e) => e.id, MAX_EVENTS)),
      onError: this.report,
    });
    const points = new Backfill<HistoryPoint>({
      fetchHistory: () => fetchHistory(info.symbol),
      onHistory: (items) => {
        const first = items[0]?.ts_us ?? Infinity;
        const older = this.points.get().filter((p) => p.ts_us < first);
        this.points.set([...older, ...items].slice(-MAX_POINTS));
      },
      onLive: (items) =>
        this.points.set(appendNewer(this.points.get(), items, (p) => p.ts_us, MAX_POINTS)),
      onError: this.report,
    });
    this.backfills = [columns, trades, events, points] as unknown as Backfill<never>[];

    const nothing = () => undefined;
    this.streams = [
      this.open("orderbook", nothing, (message) => {
        if (message.type !== "orderbook") return;
        this.book.set(message);
        this.noteLag(message);
      }),
      this.open(
        "analytics",
        () => void points.sync(),
        (message) => {
          if (message.type !== "analytics") return;
          this.analytics.set(message);
          const last = this.points.get().at(-1)?.ts_us ?? 0;
          if (message.server_ts_us - last >= 950_000) points.live([historyPoint(message)]);
        },
      ),
      this.open(
        "trades",
        () => void trades.sync(),
        (message) => {
          if (message.type === "gap") void trades.sync();
          // The first message repeats what is being fetched.
          if (message.type === "trades" && !message.snapshot) trades.live(message.trades);
        },
      ),
      this.open(
        "liquidity-events",
        () => void events.sync(),
        (message) => {
          if (message.type === "gap") void events.sync();
          if (message.type === "liquidity_events" && !message.snapshot) events.live(message.events);
        },
      ),
      this.open(
        "heatmap",
        () => void columns.sync(),
        (message) => {
          if (message.type === "gap") void columns.sync();
        },
        (data) => columns.live(decodeColumns(data)),
      ),
    ];
  }

  stop(): void {
    for (const stream of this.streams) stream.stop();
    for (const backfill of this.backfills) backfill.stop();
  }

  /** Trades and events carry exchange time and heat map columns the time of
   *  receipt. Adding this to the former puts both on one axis. */
  get lagMs(): number {
    return this.lag.value;
  }

  /** The server's clock, in milliseconds since 1970. */
  now(): number {
    return this.clockOffset === null ? Date.now() : performance.now() + this.clockOffset;
  }

  private open(
    channel: Channel,
    onOpen: () => void,
    onMessage: (message: Message) => void,
    onBinary?: (data: ArrayBuffer) => void,
  ): Stream {
    return new Stream(streamUrl(channel, this.symbol), {
      onOpen,
      onMessage: (data) => {
        try {
          if (typeof data !== "string") {
            onBinary?.(data);
            return;
          }
          const message = JSON.parse(data) as Message;
          if (message.type === "error") {
            this.problem.set(message.detail);
            return;
          }
          if (message.type === "gap") {
            this.missed.set(this.missed.get() + message.missed_messages);
          } else {
            const at = performance.now();
            this.heard[channel].set({ status: message, at });
            this.clockOffset = message.server_ts_us / 1e3 - at;
            this.problem.set(null);
          }
          onMessage(message);
        } catch (error) {
          this.report(error);
        }
      },
    });
  }

  private addColumns(items: Column[]): void {
    this.heatmap.merge(items);
    this.heatmapRevision.set(this.heatmapRevision.get() + 1);
  }

  private noteLag(message: OrderBook): void {
    if (!message.valid || message.exchange_ts_us === null || message.data_age_ms === null) return;
    const received = message.server_ts_us / 1e3 - message.data_age_ms;
    this.lag.add(received - message.exchange_ts_us / 1e3);
  }

  private report = (error: unknown): void => {
    console.error(error);
    this.problem.set(error instanceof Error ? error.message : String(error));
  };
}
