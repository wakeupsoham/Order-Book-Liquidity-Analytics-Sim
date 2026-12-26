# Known limitations

## Inherent to the data

- Levels are aggregated. Individual orders, queue position and hidden liquidity
  are not visible.
- Cancelled and traded quantity can only be told apart by inference.
- Levels outside the snapshot are unknown until they change.
- Changes within one 100 ms depth event are netted together.

## Current engine

- A refresh compares the whole known book in one step. Its cost, and engine
  speed in general, have not been benchmarked.
- A symbol that trades rarely may show STALE when it is only quiet. The
  threshold is configurable; a better liveness signal is planned.
- The decimal parser is tested with random input, not coverage-guided fuzzing:
  Apple clang does not ship libFuzzer.
- Built and tested only on macOS arm64 with Apple clang.

## Analytics

Limits of each metric are in the [methodology](ANALYTICS_METHODOLOGY.md). In
general:

- Events are inferred from aggregated data and arrive about 250 ms late.
- About a quarter of reported migrations on BTC and ETH are coincidence.
- Spoofing-like patterns are common in ordinary trading and have not been checked
  against any known case.
- Default thresholds were chosen by judgement and checked on 20 minutes of three
  symbols from one afternoon. Other markets and conditions may need other values.
- Bucket width is fixed when a session starts, even if the price later moves far.
- Live events are kept in memory only. Replay reproduces them from the recording.

## Capture and recording

- Live testing covers minutes, not days. The 24-hour disconnect is tested by
  forcing early handovers, not by waiting for a real one.
- Trades during an outage are counted as missed but not backfilled. Missed
  quotes are not counted, because quote IDs are not consecutive.
- A crash can lose about the last second of a recording. Segments are only
  forced to disk when finished, so a power cut can lose up to five minutes.
- If the disk cannot keep up, recording stops for the rest of the session.
  Capture continues and the session is marked incomplete.
- Clock offset is measured once per session over HTTP. In testing its
  uncertainty was larger than the offset itself, so exchange-to-receipt lag is
  only a rough guide.
- Nothing restarts the process if it crashes.

## API

- There is no login or encryption. Do not expose it beyond this computer without
  a proxy that adds them.
- History starts empty and is lost when the server stops. The data itself is in
  the recordings.
- Capture and API share one process and one event loop. A failure in either stops
  both, and a very slow request would delay capture.
- Tested with 41 clients on one computer, not across a network. The limit is 50
  by default.
- The code that drops silent clients extends Uvicorn internals, so its version is
  restricted.

## Web interface

- Tested only in Chrome, on one Mac. The phone layout is tested only at a phone's
  window size in Chrome, not on a phone or with touch gestures.
- Looks back 15 minutes, and only to when the server started. Recorded sessions
  cannot be opened yet.
- Trades and events are placed using the median lag, so any one of them can be off
  by its own network delay: in a 7-minute run, 95% of updates were within 0.3 s.
- The heat map cannot be read with a screen reader. The order book, trades, analytics
  and events are ordinary tables.
- Dark theme and English only. Times are in the computer's time zone.
