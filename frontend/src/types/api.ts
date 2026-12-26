// Generated from backend/obl_backend/schemas.py. Do not edit. To update:
//   python -m obl_backend.typescript > frontend/src/types/api.ts

export interface Analytics {
  symbol: string;
  state: "CONNECTING" | "BUFFERING" | "SYNCING" | "LIVE" | "STALE" | "RESYNCING" | "ERROR";
  valid: boolean;
  data_age_ms: number | null;
  exchange_ts_us: number | null;
  server_ts_us: number;
  type: "analytics";
  metrics: Metrics;
}

export interface BandDepth {
  bps: number;
  bid_qty: number;
  ask_qty: number;
  complete: boolean;
  imbalance: number | null;
}

export interface BookMetrics {
  mid: number;
  spread: number;
  spread_bps: number;
  microprice: number;
  microprice_minus_mid: number;
  imbalance: (number | null)[];
  weighted_imbalance: number | null;
  bands: BandDepth[];
}

export interface Concentration {
  hhi: number;
  top_share: number;
  largest_price: number;
  largest_qty: number;
  buckets: number;
}

export interface Config {
  symbols: SymbolConfig[];
  book_interval_ms: number;
  analytics_interval_ms: number;
  history_s: number;
  heatmap_history_s: number;
  heatmap: Record<string, unknown>;
  analytics: Record<string, unknown>;
}

export interface Detector {
  bucket_ticks: number;
  significant_qty: number | null;
  large_qty: number | null;
  walls: Wall[];
  changes: number;
  trades_matched: number;
  trades_late: number;
  view_errors: number;
}

export interface Error {
  type: "error";
  detail: string;
}

export interface Gap {
  type: "gap";
  missed_messages: number;
}

export interface Health {
  status: "ok" | "degraded";
  uptime_s: number;
  symbols: SymbolHealth[];
}

export interface Heartbeat {
  symbol: string;
  state: "CONNECTING" | "BUFFERING" | "SYNCING" | "LIVE" | "STALE" | "RESYNCING" | "ERROR";
  valid: boolean;
  data_age_ms: number | null;
  exchange_ts_us: number | null;
  server_ts_us: number;
  type: "heartbeat";
}

export interface History {
  symbol: string;
  state: "CONNECTING" | "BUFFERING" | "SYNCING" | "LIVE" | "STALE" | "RESYNCING" | "ERROR";
  valid: boolean;
  data_age_ms: number | null;
  exchange_ts_us: number | null;
  server_ts_us: number;
  points: HistoryPoint[];
}

export interface HistoryPoint {
  ts_us: number;
  state: "CONNECTING" | "BUFFERING" | "SYNCING" | "LIVE" | "STALE" | "RESYNCING" | "ERROR";
  mid: number | null;
  spread_bps: number | null;
  microprice: number | null;
  imbalance: (number | null)[] | null;
  weighted_imbalance: number | null;
  realized_vol_bps: number | null;
  buy_qty: number;
  sell_qty: number;
  ofi: number;
  ofi_normalized: number | null;
}

export interface Latency {
  count: number;
  p50: number;
  p95: number;
  p99: number;
  max: number;
}

export interface LiquidityEvent {
  id: number;
  type: "LARGE_WALL" | "WALL_ENDED" | "LIQUIDITY_ADDITION" | "LIQUIDITY_WITHDRAWAL" | "POSSIBLE_MIGRATION" | "POTENTIAL_SPOOFING_LIKE_PATTERN" | "LIQUIDITY_ABSORPTION";
  bucket_ticks: number;
  side: "bid" | "ask";
  price: number;
  to_price: number | null;
  at_us: number;
  qty: number;
  remaining_qty: number;
  executed_qty: number;
  threshold_qty: number;
  cause: string;
  emptied: boolean;
  duration_us: number;
  count: number;
  score: number | null;
}

export interface LiquidityEvents {
  symbol: string;
  state: "CONNECTING" | "BUFFERING" | "SYNCING" | "LIVE" | "STALE" | "RESYNCING" | "ERROR";
  valid: boolean;
  data_age_ms: number | null;
  exchange_ts_us: number | null;
  server_ts_us: number;
  type: "liquidity_events";
  snapshot: boolean;
  events: LiquidityEvent[];
}

export interface MarketStatus {
  symbol: string;
  state: "CONNECTING" | "BUFFERING" | "SYNCING" | "LIVE" | "STALE" | "RESYNCING" | "ERROR";
  valid: boolean;
  data_age_ms: number | null;
  exchange_ts_us: number | null;
  server_ts_us: number;
  session_id: string;
  last_update_id: number | null;
  coverage_bps: number | null;
  live_fraction: number;
  records: number;
  recording_failure: string | null;
  journal_max_queue: number;
  messages: number;
  rejected: number;
  duplicates_dropped: number;
  missed_trades: number;
  connections: number;
  handovers: number;
  snapshots_failed: number;
  engine: SyncStats;
  events: Record<string, number>;
  handling_us: Latency | null;
  exchange_lag_ms: Latency | null;
  loop_delay_ms: Latency | null;
  publish_us: Latency | null;
  subscribers: Record<string, number>;
}

export interface MarketStatusReport {
  symbols: MarketStatus[];
  clients: number;
  dropped_messages: number;
  delivery_ms: Latency | null;
}

export interface Metrics {
  book: BookMetrics | null;
  bid_concentration: Concentration | null;
  ask_concentration: Concentration | null;
  windows: WindowMetrics[];
  detectors: Detector[];
}

export interface OrderBook {
  symbol: string;
  state: "CONNECTING" | "BUFFERING" | "SYNCING" | "LIVE" | "STALE" | "RESYNCING" | "ERROR";
  valid: boolean;
  data_age_ms: number | null;
  exchange_ts_us: number | null;
  server_ts_us: number;
  type: "orderbook";
  last_update_id: number | null;
  bids: [number, number][];
  asks: [number, number][];
}

export interface SessionDetail {
  session_id: string;
  status: string;
  venue: string;
  symbol: string;
  started_at: string;
  ended_at: string | null;
  records: number | null;
  size_bytes: number;
  metadata: Record<string, unknown>;
}

export interface SessionList {
  sessions: SessionSummary[];
  unreadable: number;
}

export interface SessionSummary {
  session_id: string;
  status: string;
  venue: string;
  symbol: string;
  started_at: string;
  ended_at: string | null;
  records: number | null;
  size_bytes: number;
}

export interface Status {
  symbol: string;
  state: "CONNECTING" | "BUFFERING" | "SYNCING" | "LIVE" | "STALE" | "RESYNCING" | "ERROR";
  valid: boolean;
  data_age_ms: number | null;
  exchange_ts_us: number | null;
  server_ts_us: number;
}

export interface SymbolConfig {
  symbol: string;
  venue: string;
  session_id: string;
  price_decimals: number;
  qty_decimals: number;
}

export interface SymbolHealth {
  symbol: string;
  state: "CONNECTING" | "BUFFERING" | "SYNCING" | "LIVE" | "STALE" | "RESYNCING" | "ERROR";
  valid: boolean;
  data_age_ms: number | null;
  recording: boolean;
}

export interface SyncStats {
  events_applied: number;
  events_ignored_old: number;
  events_ignored_state: number;
  events_rejected: number;
  sequence_gaps: number;
  resyncs: number;
  responses_ignored: number;
  refreshes_ok: number;
  refreshes_failed: number;
  audit_mismatches: number;
}

export interface Trade {
  id: number;
  ts_us: number;
  price: number;
  qty: number;
  side: "buy" | "sell";
}

export interface Trades {
  symbol: string;
  state: "CONNECTING" | "BUFFERING" | "SYNCING" | "LIVE" | "STALE" | "RESYNCING" | "ERROR";
  valid: boolean;
  data_age_ms: number | null;
  exchange_ts_us: number | null;
  server_ts_us: number;
  type: "trades";
  snapshot: boolean;
  trades: Trade[];
}

export interface Wall {
  bucket_ticks: number;
  side: "bid" | "ask";
  price: number;
  qty: number;
  peak_qty: number;
  executed_qty: number;
  opened_us: number;
}

export interface WindowMetrics {
  window_s: number;
  coverage: number;
  spread_bps_mean: number | null;
  spread_bps_stddev: number | null;
  realized_vol_bps: number | null;
  imbalance_mean: number | null;
  imbalance_stddev: number | null;
  concentration_mean: number | null;
  buy_qty: number;
  sell_qty: number;
  buy_count: number;
  sell_count: number;
  large_count: number;
  mean_trade_qty: number | null;
  trade_imbalance: number | null;
  ofi: number;
  ofi_updates: number;
  ofi_normalized: number | null;
}
