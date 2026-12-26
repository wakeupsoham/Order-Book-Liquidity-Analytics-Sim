# API

`obl serve` captures the configured symbols, records them, and serves the live
engines over HTTP and WebSocket from the same process. Interactive documentation
of every HTTP field is at `/docs` while it runs.

There is no login. By default it listens only on this computer.

## Conventions

- Prices and quantities are in ordinary units, as numbers.
- Times ending in `_us` are microseconds since 1970, in UTC.
- Quantities are totals at a price level or bucket, never individual orders.
- `symbol` is optional everywhere; the default is the first configured symbol.
- Market data responses and messages, except `gap`, `error` and binary heat map
  columns, carry these fields:

| Field | Meaning |
|---|---|
| `state` | CONNECTING, BUFFERING, SYNCING, LIVE, STALE, RESYNCING or ERROR |
| `valid` | Whether the data may be shown as live |
| `data_age_ms` | Time since the last book update arrived |
| `exchange_ts_us` | Exchange time of that update |
| `server_ts_us` | When this message was built |

When `valid` is false no book levels are sent, so an old book cannot be mistaken
for a live one.

## HTTP

| Endpoint | Returns | Parameters |
|---|---|---|
| `/api/health` | 200 if every symbol is LIVE and recording, else 503 | |
| `/api/market/status` | Counters and latencies | `symbol` (default all) |
| `/api/config` | Active settings, read-only | |
| `/api/orderbook/current` | Best levels | `depth` 1–1000 |
| `/api/analytics/current` | All [metrics](ANALYTICS_METHODOLOGY.md) | |
| `/api/analytics/history` | One point per second | `since_us`, `limit` |
| `/api/liquidity/events` | Newest events, oldest first | `type` (repeatable), `bucket_ticks`, `after_id`, `limit` |
| `/api/trades/recent` | Newest trades, oldest first | `limit` 1–10,000 |
| `/api/heatmap` | Binary columns, oldest first | `after_index`, `limit` |
| `/api/sessions` | Recordings on disk, newest first | `limit` |
| `/api/sessions/{session_id}` | One recording's `session.json` | |

Errors are `{"detail": ...}`: 404 for an unknown symbol or session, 422 for an
invalid parameter, 500 for a recording that cannot be read.

History covers only the current run: by default an hour of metrics, 15 minutes of
heat map, 10,000 trades and 20,000 events. Event IDs restart with the server.

## WebSocket

Connect to `/ws/<channel>?symbol=BTCUSDT`. Streams only send; a client that sends
a message is disconnected.

| Channel | Sends | If a client falls behind |
|---|---|---|
| `orderbook` | Top 20 levels, every 100 ms | It gets only the newest |
| `analytics` | All metrics, every 200 ms | It gets only the newest |
| `trades` | Batches, at most every 100 ms | Oldest dropped after 50 messages, then a gap message |
| `liquidity-events` | Batches, when found | As above |
| `heatmap` | Binary columns, about 4 per second | As above, after 40 |

- The first message is the current state. For `trades` and `liquidity-events` it
  has `"snapshot": true` and up to 100 recent items. For `heatmap`, subscribe,
  then fetch `/api/heatmap` and discard repeated indexes.
- `{"type": "gap", "missed_messages": 7}` means that many messages were dropped at
  this point. Fetch what is missing over HTTP.
- `trades`, `liquidity-events` and `heatmap` also send a `heartbeat` every second.
  **If nothing arrives on any channel for about 3 seconds, treat the data as
  stale.**

| Close code | Meaning |
|---|---|
| 1003 | The client sent a message |
| 1008 | Unknown symbol |
| 1011 | No answer to a ping within 10 seconds |
| 1012 | The server is shutting down |
| 1013 | Too many clients; try later |

Browsers may connect only from the server's own address or one in
`OBL_API_ORIGINS`. Others are refused with HTTP 403.

## Heat map columns

Each column covers 250 ms. It is shorter if the book was lost or replaced, so
outages appear as gaps in time. Little-endian:

| Offset | Type | Field |
|---|---|---|
| 0 | u16 | Format version, 1 |
| 2 | u16 | `B`, number of bid rows |
| 4 | u16 | `A`, number of ask rows |
| 6 | u16 | Unused |
| 8 | u32 | Column index |
| 12 | u32 | Length of this column in bytes, header included |
| 16 | f64 | Start, milliseconds since 1970 |
| 24 | f64 | End |
| 32 | f64 | Height of a row, in price |
| 40 | f64 | Lower price of the first bid row |
| 48 | f64 | Lower price of the first ask row |
| 56 | f64 | Best bid at the end of the column |
| 64 | f64 | Best ask |
| 72 | f32 × `B` | Bids: average quantity, weighted by time |
| | f32 × `B` | Bids: largest quantity |
| | f32 × `A` | Asks: average |
| | f32 × `A` | Asks: largest |

Rows go up in price. NaN means unknown, which is different from zero. Columns can
be concatenated; every length is a multiple of 8.

`OBL_HEATMAP` changes `column_ms` (250), `bin_bps` (0.25, the row height) and
`band_bps` (50, the distance covered on each side of the mid price).

## Slow clients and shutdown

Publishing puts a message in each client's mailbox and never waits. A client that
stops reading is pinged after 10 seconds and disconnected about 10 seconds later.

On Ctrl-C or SIGTERM the server closes every stream with 1012, then finishes the
recordings. If the capture fails, the server stops with a non-zero exit code
instead of serving old data.

## Measured latency

One run on 26 December 2026: BTCUSDT, ETHUSDT and SOLUSDT live, 40 reading
clients for 50 seconds, all on one Apple silicon Mac.

| Measurement | p50 | p99 | Max |
|---|---|---|---|
| Queueing a message to handing it to the operating system | 0.57 ms | 2.4 ms | 6.6 ms |
| Book message built to parsed by the client | 1.2 ms | 2.7 ms | 6.0 ms |

The server used 7.6% of one CPU core and 119 MB of memory. The first row is
`delivery_ms` in `/api/market/status` and covers its last 5,000 messages or so.
Neither includes a network. Fuller benchmarks are planned.
