# Order book reconstruction

Source: Binance's
[How to manage a local order book correctly](https://github.com/binance/binance-spot-api-docs/blob/master/web-socket-streams.md#how-to-manage-a-local-order-book-correctly),
read on 2026-12-22.

## Algorithm

`L` is the book's last update ID. Each depth event covers IDs `[U, u]`.

1. Open the stream and buffer events (bounded).
2. Once one event is buffered, request a REST snapshot.
3. If the snapshot's ID is below the first buffered `U`, request another.
4. Load the snapshot and set `L` to its ID.
5. Ignore events with `u <= L`.
6. Apply events with `U <= L + 1 <= u`, then set `L = u`. The first one applied
   makes the book LIVE.
7. `U > L + 1` is a gap: clear the book and resynchronize.
8. If bid >= ask after a whole event, clear the book and resynchronize.

**A difference from the documentation.** Binance says the first event kept
should contain the snapshot ID within `[U, u]`. In three probe runs, `U` was
exactly `snapshot ID + 1`. That is contiguous but fails the literal check, so
step 6 uses `L + 1`.

## States

```mermaid
stateDiagram-v2
  [*] --> CONNECTING
  CONNECTING --> BUFFERING: connected
  BUFFERING --> SYNCING: snapshot received
  SYNCING --> BUFFERING: snapshot too old or invalid
  SYNCING --> LIVE: first contiguous event
  LIVE --> STALE: silence
  STALE --> LIVE: contiguous event
  LIVE --> RESYNCING: gap, bad data, failed audit, disconnect
  STALE --> RESYNCING: gap, bad data, long silence, disconnect
  BUFFERING --> RESYNCING: bad data or full buffer
  SYNCING --> RESYNCING: gap or bad data
  RESYNCING --> BUFFERING: connection healthy
  RESYNCING --> CONNECTING: connection lost
  BUFFERING --> CONNECTING: silence or disconnect
  SYNCING --> CONNECTING: silence or disconnect
  ERROR --> CONNECTING: slow retry
```

Any state that records a failure can also enter ERROR once retries run out.

- **Only LIVE is valid.** STALE keeps the last book, but it must be labelled.
- **Backoff:** the first failure retries immediately, then delays double from
  1 s to 30 s. Eight consecutive failures lead to ERROR and a retry after 60 s.
  Ten stable seconds LIVE clear the count.
- **Repeated events do not count as fresh data,** so they cannot hide a stalled
  feed.

Defaults are in `SyncConfig`.

## Refresh and audit

A snapshot holds a limited number of levels. For BTCUSDT, 5,000 per side reached
only about 3% from the price. The book records the range it fully knows, and
depth queries report whether they stayed inside it.

While LIVE, the engine periodically requests a new snapshot, and does so early
if price approaches the edge of the known range. It rolls the snapshot forward
through recent events to the live book's update ID, then compares every level in
the range both know:

- all equal: the refreshed book replaces the old one, re-centring the range;
- any difference: the live book is wrong, so it is cleared and rebuilt.

## Aggregated levels, not orders

The public feed gives the total quantity at each price. It never identifies
individual orders, so the book cannot show queue position, order count, or
whether a decrease was a trade or a cancellation.

## How this was tested

- Unit tests for every rule above.
- Random updates compared with a deliberately naive model.
- A simulated exchange with a known true book, seen through a network that
  drops, repeats, reorders and rejects messages, disconnects, and fails
  snapshots. Whenever the engine is LIVE, its book must equal the true one.
- Fourteen bugs planted one at a time in the engine; the suite caught them all.
- About 50 s of real BTCUSDT and ETHUSDT data, captured 2026-12-22: three audits
  each with no mismatches. With one real event removed, the engine reported the
  gap, recovered, and finished with the same digest as the undamaged run.

The last two were one-off checks and are not part of the automated suite.
