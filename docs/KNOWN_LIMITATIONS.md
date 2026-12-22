# Known limitations

## Inherent to the data

- Levels are aggregated. Individual orders, queue position and hidden liquidity
  are not visible.
- Cancelled and traded quantity can only be told apart by inference.
- Levels outside the snapshot are unknown until they change.
- Changes within one 100 ms depth event are netted together.

## Current engine

- It has never run against a live connection. Real data was replayed from short
  captures of a calm market.
- A refresh compares the whole known book in one step. Its cost, and engine
  speed in general, have not been benchmarked.
- The number of levels in one incoming event is not capped in the engine. The
  connector must cap message size (milestone 3).
- A symbol that trades rarely may show STALE when it is only quiet. The
  threshold is configurable; a better liveness signal is planned.
- After a refresh, levels outside the new known range disappear from the book.
  Event detection must not treat that as withdrawn liquidity (milestone 4).
- The decimal parser is tested with random input, not coverage-guided fuzzing:
  Apple clang does not ship libFuzzer.
- Built and tested only on macOS arm64 with Apple clang.
