# Order Book & Liquidity Analytics

A research platform that rebuilds a live limit order book from public exchange
data and analyses its liquidity. Market data only: no order execution and no
private API keys.

**Status:** captures live Binance Spot data, rebuilds the order book, records
every input and can replay a recording to prove it matches. There is no API or
user interface yet.

| Milestone | State |
|---|---|
| 1. Architecture and data contracts | Done |
| 2. C++ order book and sync state machine | Done |
| 3. Binance ingestion and recording | Done |
| 4. Metrics and liquidity event detection | Next |
| 5. Backend API | Planned |
| 6. Frontend and heat map | Planned |
| 7. Replay controls and UI | Planned |
| 8. Benchmarks and hardening | Planned |

## Install

Requires Python 3.12+, CMake 3.25+, Ninja and a C++20 compiler. Developed with
Python 3.14 and Apple clang 21 on macOS (arm64); other platforms are untested.

```bash
python3 -m venv .venv
.venv/bin/pip install -e ".[dev]"
```

`requirements-dev.lock` lists the exact versions used in development.

## Capture live data

```bash
.venv/bin/obl capture --duration 60
```

Without `--duration` it runs until Ctrl-C. Each symbol gets its own directory
under `data/`. Check a recording by replaying it through the engine:

```bash
.venv/bin/obl verify data/<session>
```

If the process was killed, run `obl recover data/<session>` first. Settings are
environment variables, listed in [.env.example](.env.example).

## Test

```bash
.venv/bin/pytest
```

That suite uses a local fake exchange. To test against the real one:

```bash
.venv/bin/pytest -n 0 -m live
```

## Build and test the engine alone

The first configure downloads Catch2 at a pinned version and checksum.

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
- [Capture and recording](docs/CAPTURE.md)
- [Known limitations](docs/KNOWN_LIMITATIONS.md)
