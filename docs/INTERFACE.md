# Web interface

![The dashboard on live BTCUSDT data](images/dashboard.jpg)

`obl serve` serves the built interface at http://127.0.0.1:8000. It needs a
browser with WebGL2, which all current ones have.

## Reading it

**Blue is buying interest and orange is selling interest, everywhere:** bids and
aggressive buys, asks and aggressive sells. Triangles pointing up are buys and
down are sells, so colour is never the only clue. Green, yellow and red are used
only for the state of the connection.

| Part | Shows |
|---|---|
| Header | Symbol, mid price, sync state, validity, time and age of the last update |
| Heat map | Displayed quantity at each price over time, with quotes, trades and events |
| Bars right of the heat map | The book now, on the same price axis |
| Strip below | Traded volume, book imbalance, order flow imbalance or volatility |
| Order book | The 20 best levels of each side, with running totals |
| Trades, Analytics, Liquidity events | See the [methodology](ANALYTICS_METHODOLOGY.md) |

| To | Do |
|---|---|
| Read a price and time | Point at the heat map |
| Zoom time | Scroll, or `+` and `−` |
| Zoom price | Shift and scroll, scroll over the price axis, or drag it |
| Move | Drag, or the arrow keys |
| Return to live | The button, a double click, or `Home` |
| See an event on the heat map | Select it in the list |
| Share a symbol | `?symbol=ETHUSDT` in the address |

You can look back 15 minutes. Replaying recorded sessions is the next milestone.

## When data is not live

If the exchange goes quiet, the book is being rebuilt, or the server cannot be
reached, the header and heat map say so, and the order book and analytics are
removed rather than left on screen. On the heat map the outage stays as a gap.
The page declares itself disconnected after 3 seconds without a message, whatever
the connection claims.

## How the heat map is drawn

**Data.** The engine produces a column every 250 ms with the time-weighted average
and largest quantity in each price row. The page fetches the last 15 minutes, then
appends columns from the stream. Columns that arrive during the fetch wait for it.
After a reconnect, or if the server reports dropped messages, the missing part is
fetched again.

**Long windows.** When a column would be narrower than a pixel, the page draws
merged columns of 1 or 4 seconds. Averages are weighted by time and the largest
quantity is kept, so nothing is skipped. Columns are never merged across an outage.
If several price rows share a pixel, the largest is shown.

**Drawing.** Columns are kept in a floating-point texture, and only new ones are
uploaded. The shader looks up each pixel's quantity and colours it. Changing the
colours or scale therefore needs no new data.

**Colour scale.** Quantity runs from the background colour to near white. Each ramp
gets steadily lighter, which a test checks. The top is set from what is visible: by
default, the largest 1% of cells share the brightest colour. The legend shows the
value.

**Empty and unknown differ.** Dark means nothing was displayed. Grey means not
known: an outage, or prices beyond the 50 bps the engine records on each side.

**One time axis.** Columns carry the time of receipt, while trades and events carry
exchange time. The page adds the median lag of the last minute to the latter. On the
development computer, whose clock runs behind, that lag was about −0.2 s.

React draws the panels. The heat map and its overlay run outside it and redraw only
when something changed, at most once per screen refresh.

## Development

```bash
cd frontend && npm ci
```

```bash
npm run dev
```

This serves http://localhost:5173 and passes API requests to `obl serve`, which must
be running. The types in `src/types/api.ts` are generated from the backend's schemas,
and a backend test fails if they are out of date.

| Command | Checks |
|---|---|
| `npm run typecheck`, `npm run lint` | Types and common mistakes |
| `npm test` | Decoding, merging, view, colours, reconnection, settings |
| `npm run e2e` | The built page in Chrome (run `npm run build` first) |

The browser tests run the real server on a fake exchange and make it go quiet and
restart. One uses simulated data to compare the colour of heat map pixels with the
quantity they stand for.

## Measured performance

Live BTCUSDT on 26 December 2026, in headless Chrome on an Apple M4 with its own
graphics card, a 1512 × 900 window at double resolution.

| | Watching 5 minutes of history | Dragging and zooming, up to 15 minutes |
|---|---|---|
| Screen refreshes | 60 a second | 59 a second |
| Longest gap between two | 18 ms | 110 ms, once |
| Drawing the heat map, median | 0.7 ms | 0.7 ms |
| Drawing the heat map, 95% under | 2.1 ms | 1.7 ms |
| Script, share of one CPU core | 2% | 6% |

Each column of the table is one 8-second measurement, 10 minutes after the server
started. Drawing time is the time spent in script; it excludes the graphics card.
The page shows its own figure in the footer.

The page was also left open for 10 minutes. It kept 60 refreshes a second in every
sample. Script memory rose from 3.2 to 6.8 MB as history filled, and the number of
page elements levelled off after 5 minutes. That figure excludes the heat map
columns, which are limited to 15 minutes. Longer runs have not been measured.
