# Data contracts

The engine uses the depth and control inputs today. Trades and best quotes are
specified here for milestones 3 and 4.

## Units

| Quantity | Representation |
|---|---|
| Price | int64 count of 10^-`price_decimals` |
| Quantity | int64 count of 10^-`qty_decimals` |
| Exchange time | int64 microseconds since the Unix epoch |
| Local monotonic time | int64 nanoseconds, arbitrary origin |

Scales come from the exchange's `tickSize` and `stepSize`. They are recorded
with each session, because exchanges can change them.

Limits on untrusted input: price in 1..10^15, quantity in 0..4x10^13, at most
200,000 levels per side. Together these guarantee that summing a side cannot
overflow int64; `types.hpp` checks this at compile time.

## Envelope

| Field | Type | Notes |
|---|---|---|
| `schema_version` | int | |
| `session_id`, `conn_id` | id | Provenance |
| `ingest_seq` | uint64 | Total order of engine inputs, and the replay order |
| `venue`, `symbol`, `kind` | enum / string | |
| `exchange_ts_us` | int64, nullable | Absent on `BookTicker` and snapshots |
| `recv_wall_us` | int64 | Compare with exchange time; includes clock offset |
| `recv_mono_ns` | int64 | The only clock used for local latency |

## Payloads

| Kind | Fields |
|---|---|
| `DepthDiff` | `first_id` (U), `last_id` (u), `bids[]`, `asks[]` |
| `DepthSnapshot` | `last_update_id`, `limit`, `bids[]`, `asks[]`, request and response times |
| `AggTrade` | `agg_id`, `price`, `qty`, `trade_ts_us`, `aggressor` |
| `BookTicker` | `update_id`, best bid and ask price and quantity |
| `Control` | connected, disconnected, snapshot failed, depth rejected, tick |

- Depth quantities are absolute replacements. Zero removes the level.
- If a price repeats within one depth event, the last entry wins.
- Binance's `m = true` means the buyer was the maker, so the aggressor is the
  **seller**.

## Engine actions

| Action | Expected answer, carrying the same ID |
|---|---|
| `ConnectAction{conn_id}` | `on_connected` or `on_disconnected` |
| `SnapshotAction{request_id, refresh}` | `on_snapshot` or `on_snapshot_failed` |

Answers with an old or unknown ID are counted and ignored. `on_tick` must be
called about every 100 ms, because all timeouts are evaluated there.
