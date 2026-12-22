# Order Book & Liquidity Analytics

A research platform that rebuilds a live limit order book from public exchange
data and analyses its liquidity. Market data only: no order execution and no
private API keys.

**Status:** the C++ order book and synchronization engine is built and tested.
There is no live connection, API or user interface yet.

| Milestone | State |
|---|---|
| 1. Architecture and data contracts | Done |
| 2. C++ order book and sync state machine | Done |
| 3. Binance ingestion and recording | Next |
| 4. Metrics and liquidity event detection | Planned |
| 5. Backend API | Planned |
| 6. Frontend and heat map | Planned |
| 7. Replay controls and UI | Planned |
| 8. Benchmarks and hardening | Planned |

## Build and test the engine

Requires CMake 3.25+, Ninja and a C++20 compiler. Developed with Apple clang 21
on macOS (arm64); other platforms are untested. The first configure downloads
Catch2 at a pinned version and checksum.

```bash
cd engine
cmake --preset release
cmake --build --preset release
ctest --preset release
```

Other presets: `debug`, and `sanitize` (AddressSanitizer and
UndefinedBehaviorSanitizer).

## Documentation

- [Architecture](docs/ARCHITECTURE.md)
- [Data contracts](docs/DATA_CONTRACTS.md)
- [Order book reconstruction](docs/ORDERBOOK_RECONSTRUCTION.md)
- [Known limitations](docs/KNOWN_LIMITATIONS.md)
