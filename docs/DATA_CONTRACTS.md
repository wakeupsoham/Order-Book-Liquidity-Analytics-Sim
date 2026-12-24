# Data contracts

The engine uses the depth and control inputs today. Trades and best quotes are
recorded, and the engine will use them from milestone 4.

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

## Record

Every recorded row has these fields, whatever its kind:

| Field | Type | Notes |
|---|---|---|
| `seq` | int64 | Total order of the session, and the replay order |
| `kind` | string | See below |
| `recv_wall_us` | int64 | Compare with exchange time; includes clock offset |
| `recv_mono_ns` | int64 | The only clock used for local latency |

These are filled where they apply:

| Field | Type | Notes |
|---|---|---|
| `exchange_ts_us` | int64 | Absent on quotes and snapshots |
| `conn_id`, `request_id` | int64 | Match answers to engine actions |

Values that hold for the whole session (schema version, venue, symbol, scales,
sync configuration) are in its `session.json`.

## Kinds

| Kind | Role | Fields |
|---|---|---|
| `depth` | Input | `first_id` (U), `last_id` (u), `bids`, `asks` |
| `snapshot` | Input | `request_id`, `last_id`, `snapshot_limit`, `bids`, `asks` |
| `start`, `tick`, `connected`, `disconnected`, `depth_rejected`, `snapshot_failed` | Input | IDs, and any error in `detail` |
| `trade` | Data | `trade_id`, `price`, `qty`, `trade_ts_us`, `buyer_is_maker`, first and last individual trade IDs |
| `book_ticker` | Data | `last_id`, one-level `bids` and `asks`; empty if a side has no quote |
| `rejected` | Note | Reason and start of the bad message, in `detail` |
| `handover` | Note | A planned connection switch |
| `checkpoint` | Check | `state` and book `digest` after the previous record |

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
