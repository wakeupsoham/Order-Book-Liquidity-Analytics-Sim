# Order Book & Liquidity Analytics

A research platform that rebuilds a live limit order book from public exchange
data and analyses its liquidity. Market data only: no order execution and no
private API keys.

**Status:** captures live Binance Spot data, rebuilds the order book, calculates
liquidity metrics, detects liquidity events and records every input. Replaying a
recording proves the results match. A web interface shows it all live. Replaying
sessions in the interface is next.

![Live BTCUSDT liquidity heat map](docs/images/dashboard.jpg)

| Milestone | State |
|---|---|
| 1. Architecture and data contracts | Done |
| 2. C++ order book and sync state machine | Done |
| 3. Binance ingestion and recording | Done |
| 4. Metrics and liquidity event detection | Done |
| 5. Backend API | Done |
| 6. Frontend and heat map | Done |
| 7. Replay controls and UI | Next |
| 8. Benchmarks and hardening | Planned |

## Install

Requires Python 3.12+, CMake 3.25+, Ninja, a C++20 compiler and Node.js 22.13+ or 24+.
Developed with Python 3.14, Apple clang 21 and Node.js 25 on macOS (arm64); other
platforms are untested.

```bash
python3 -m venv .venv
.venv/bin/pip install -e ".[dev]"
```

```bash
npm --prefix frontend ci
```

```bash
npm --prefix frontend run build
```

`requirements-dev.lock` lists the exact versions used in development.

## Run it

```bash
OBL_SYMBOLS=BTCUSDT,ETHUSDT,SOLUSDT .venv/bin/obl serve
```

Open http://127.0.0.1:8000. The page is explained in [Web interface](docs/INTERFACE.md).
Everything shown is also recorded under `data/`. The same address serves the
[API](docs/API.md), with a browsable list of endpoints at `/docs`.

Settings are environment variables, listed in [.env.example](.env.example).

## Record and check without the interface

```bash
.venv/bin/obl capture --duration 60
```

Without `--duration` it runs until Ctrl-C. Each symbol gets its own directory
under `data/`. Check a recording by replaying it through the engine:

```bash
.venv/bin/obl verify data/<session>
```

Export its metrics (one row per second) and liquidity events as JSON lines:

```bash
.venv/bin/obl analyze data/<session> --out results
```

If the process was killed, run `obl recover data/<session>` first.

## Reading the results

Event names describe patterns in public data. They never establish why an order
changed or who placed it. See the
[methodology](docs/ANALYTICS_METHODOLOGY.md) before relying on them.

## Test

```bash
.venv/bin/pytest
```

That suite uses a local fake exchange. The interface has its own tests, described in
[Web interface](docs/INTERFACE.md#development). To test against the real exchange:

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
- [Analytics methodology](docs/ANALYTICS_METHODOLOGY.md)
- [Web interface](docs/INTERFACE.md)
- [API reference](docs/API.md)
- [Capture and recording](docs/CAPTURE.md)
- [Known limitations](docs/KNOWN_LIMITATIONS.md)
