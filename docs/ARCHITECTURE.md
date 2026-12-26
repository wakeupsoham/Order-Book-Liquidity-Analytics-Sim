# Architecture

Built so far: the engine, the connector, normalizer and journal, the gateway,
the frontend, and replay from the command line. PostgreSQL and the replay worker
behind the gateway are the agreed design.

## Overview

```mermaid
flowchart LR
  subgraph Binance
    WS[depth / aggTrade / bookTicker]
    REST[REST depth snapshot]
  end
  subgraph Service[Python process]
    CON[Connector] --> NORM[Normalizer + sequencer]
    NORM --> ENG
    NORM --> JRN[Journal writer]
    subgraph ENG[C++ engine]
      SYNC[Sync state machine] --> BOOK[Order book]
      BOOK --> MET[Metrics]
      BOOK --> DET[Event detection]
      BOOK --> HEAT[Heat map sampler]
    end
    ENG -->|actions: connect, fetch snapshot| CON
    ENG --> GW[FastAPI gateway]
  end
  WS --> CON
  REST --> CON
  JRN --> PQ[(Parquet: raw events)]
  ENG --> PG[(PostgreSQL: sessions, metrics, events)]
  PQ --> RPL[Replay worker: same engine]
  RPL --> GW
  GW --> UI[React + WebGL2]
```

| Component | Responsibility |
|---|---|
| Connector (Python) | WebSocket, REST snapshots, rate limits |
| Normalizer (Python) | Validation, typed events, one global sequence number |
| Journal (Python) | Records every engine input in order |
| Engine (C++) | Sync, book, metrics, event detection |
| Gateway (FastAPI) | REST, WebSocket fan-out, backpressure |
| Replay worker | Separate process feeding a journal to the same engine |
| Frontend | WebGL2 heat map and React panels |

## Key decisions

**The engine has no clock and does no I/O.** Every input carries a timestamp;
connection attempts and snapshot requests are returned as actions. Identical
inputs therefore give identical results, so replay runs the production code.

**One process.** BTCUSDT produced about 140 messages/s in a 208 s sample on
2026-12-22. Running the engine separately would add serialization and new
failure modes for little gain. The C++ library does not depend on Python, so it
can be moved out later.

**Integers for price and quantity.** Decimal strings convert exactly, at each
symbol's own scale. Input that does not fit the scale is rejected, not rounded.

**`std::map` for each side.** It is ordered, simple and keeps the best price at
`begin()`. A sorted vector may be faster because most updates land near the
touch; it will replace the map only if a benchmark shows it matters.

**One owner per book.** The engine is single-threaded. Other threads will get
immutable copies, so the book needs no locks.

**Timer ticks set the pace.** The gateway builds messages on the engine's 100 ms
tick, once for all clients, so neither a burst of market data nor more clients
multiply the work. Each client has its own mailbox and publishing never waits.

**The gateway keeps history in memory for now.** It is bounded and lost on
restart. Recordings on disk can rebuild all of it, so PostgreSQL arrives with the
replay interface, which is the first thing to need queries across sessions.

**The frontend's types are generated from the backend's.** A field cannot be renamed
on one side only: a test compares the generated file with the schemas.

**The heat map is drawn by our own WebGL2 code.** Charting libraries draw one shape
per cell, and a 15-minute window has over a million cells. As a texture, only new
columns are uploaded. How it works is in [Web interface](INTERFACE.md).

**Fail closed.** Any error clears the book. `live_book()` returns null unless
the state is LIVE, so stale data cannot be read as live by accident.

**`Result` instead of `std::expected`.** The latter is C++23 and is not
available in C++20 mode on the toolchain used here.

**`bookTicker` is a required stream.** Order flow imbalance is defined on every
change at the best quote; 100 ms depth events show only the net change.

**Journal first, Parquet second.** A crash while writing leaves a Parquet file
unreadable, so events go to an append-only Arrow stream and are compacted later.

## Frontend channels

| Channel | Default rate | Slow client |
|---|---|---|
| `/ws/orderbook` (top 20) | 10 Hz | Keep only the latest |
| `/ws/analytics` | 5 Hz | Keep only the latest |
| `/ws/heatmap` (binary) | 4 columns/s | Drop, then backfill over REST |
| `/ws/trades` | 100 ms batches | Bounded queue with a gap marker |
| `/ws/liquidity-events` | On event | Bounded queue with a gap marker |

Every JSON data message carries sync state, validity and data age; the binary
heat map stream sends them in its heartbeats. The browser marks itself stale if
heartbeats stop. Details are in the [API reference](API.md).
