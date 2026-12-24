# Capture and recording

## One path for every input

Messages, timer ticks, snapshots and lost connections all go through one
function, `SymbolCapture._apply`:

1. give the record the next sequence number;
2. append it to the journal;
3. apply it to the engine through `EngineDriver`;
4. carry out what the engine asks for: connect, or fetch a snapshot.

This runs on one event loop, so the recorded order is exactly the order the
engine saw. Replay sends the same records through the same `EngineDriver`.

The engine decides when to retry, time out or resynchronize. The Python code only
carries it out.

## Bad messages

| Message | Result |
|---|---|
| Malformed or invalid depth | An update is missing, so the book is rebuilt |
| Too broken to identify | Treated as lost depth, because it might have been |
| Malformed trade or quote | Recorded as `rejected`; the book is unaffected |

Messages over 4 MiB, REST responses over 8 MiB and more than 20,000 levels per
side in one message are refused.

## Planned handover

Binance closes every connection after 24 hours. After 23 hours, or when the
exchange sends `serverShutdown`, a second connection opens beside the first and
its messages are held until they join on to what the first has delivered.

Depth, trades and quotes must each join separately. Binance does not order the
streams relative to each other, so a trade can still be in flight on the old
connection after its depth has caught up.

## Rate limits

All symbols share one request budget, because Binance limits by IP address. The
default uses at most half of the allowed weight. After HTTP 429 or 418, nothing
is sent until the `Retry-After` time has passed.

## Recording format

```
data/<session>/
  session.json      metadata, engine configuration, final summary
  000000.parquet    finished five-minute segments
  000001.arrows     the segment being written
```

A Parquet file is unreadable until it is finished, so the current segment is an
Arrow stream, flushed about once a second. When it is complete it is converted
to Parquet, read back and compared, and only then deleted.

Writing happens on a separate thread behind a bounded queue. If writing fails or
falls too far behind, recording stops for the rest of the session. The file is
then a correct prefix of the session instead of a recording with a hole in it.

## Checkpoints

Every 10 seconds, and at shutdown, the live engine's state, a hash of its whole
book and a hash of all liquidity events and flow totals are recorded.
`obl verify` rebuilds everything from the inputs alone and compares all three at
every checkpoint.

## How this was tested

- The automated suite runs the whole path against a local fake exchange that
  drops, repeats, reorders and corrupts messages, disconnects, stalls, rate-limits
  and serves bad snapshots. After every input a LIVE book must equal the
  exchange's true book, and every recording must replay to the same result.
- Seventeen bugs planted one at a time in the Python code; the suite caught them
  all.
- A live test forces a handover and drops one real message on BTCUSDT.
- One recording was cut off with `kill -9`, then recovered and verified.
- A 20-minute live soak on 2026-12-24, on one Apple M4 Mac:

| | BTCUSDT | ETHUSDT | SOLUSDT |
|---|---|---|---|
| Messages | 243,789 | 148,516 | 48,742 |
| Sequence gaps, missed trades | 0 | 0 | 0 |
| Snapshot audits passed | 9 of 9 | 9 of 9 | 9 of 9 |
| Replay checkpoints matched | 120 of 120 | 120 of 120 | 120 of 120 |
| Time LIVE, including startup | 99.8% | 99.8% | 99.7% |
| Recording size | 7.9 MB | 5.5 MB | 2.0 MB |

The book went STALE ten times in total, for network stalls of over two seconds,
and resumed each time without a gap. The planted bugs, `kill -9` and soak were
one-off checks. No handover happened during the soak.
