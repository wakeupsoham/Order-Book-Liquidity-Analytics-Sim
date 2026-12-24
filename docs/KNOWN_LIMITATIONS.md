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
- After a refresh, levels outside the new known range disappear from the book.
  Event detection must not treat that as withdrawn liquidity (milestone 4).
- The decimal parser is tested with random input, not coverage-guided fuzzing:
  Apple clang does not ship libFuzzer.
- Built and tested only on macOS arm64 with Apple clang.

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
