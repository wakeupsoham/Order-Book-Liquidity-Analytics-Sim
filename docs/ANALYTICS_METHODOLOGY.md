# Analytics methodology

What each metric and event means, how it is calculated, and what it cannot tell
you. The code is in `engine/src/metrics.cpp`, `flow.cpp`, `analytics.cpp` and
`detector.cpp`.

## Conventions

- The engine works in integer **ticks** (price) and **lots** (quantity).
  `obl analyze` converts them to ordinary units.
- `Pb`, `Qb`, `Pa`, `Qa` are the best bid and ask price and quantity.
- 1 bps is 0.01%. Distances are measured from mid.
- An undefined value is empty (`null`), never zero.
- Book metrics exist only while the book is LIVE. Nothing is calculated from a
  stale or unsynchronized book.
- Windows cover `(now − length, now]`, by local receipt time. Defaults are 10 s,
  60 s and 300 s.
- Settings named below can be changed with `OBL_ANALYTICS` or
  `obl analyze --set`.

## Book metrics

### Mid price

- **Formula:** `(Pb + Pa) / 2`
- **Input, units:** order book; price.
- **Interpretation:** a reference price. Nobody can necessarily trade at it.
- **Edge cases:** empty if either side is empty.
- **Limitations:** ignores size, and moves in half ticks.

### Spread

- **Formula:** `Pa − Pb`, and in basis points `(Pa − Pb) / mid × 10000`
- **Input, units:** order book; price and bps.
- **Interpretation:** the cost of an immediate round trip in very small size.
- **Edge cases:** always positive, because a crossed book is rejected as invalid.
- **Limitations:** on BTCUSDT it is nearly always one tick (about 0.002 bps), so
  it says little there. Depth is more informative.

### Order book imbalance

- **Formula:** `(B − A) / (B + A)`, where `B` and `A` are the bid and ask
  quantities over the best N levels (`imbalance_levels`: 5, 10, 20) or within a
  distance of mid (`depth_bands_bps`: 5, 10, 25, 50).
- **Input, units:** order book; no unit, from −1 (all asks) to +1 (all bids).
- **Interpretation:** positive means more displayed buying interest.
- **Edge cases:** empty if a side has fewer than N levels, if the band is not
  fully known, or if both sides are empty in the band.
- **Limitations:** displayed orders can be cancelled at any time. On BTCUSDT the
  best 20 levels spanned only about 0.6 bps, so use the bands to judge real depth.

### Microprice

- **Formula:** `(Pa × Qb + Pb × Qa) / (Qb + Qa)`. Calculated as mid plus
  `spread / 2 × (Qb − Qa) / (Qb + Qa)`, which is the same but loses less precision.
- **Input, units:** order book; price. `microprice − mid` is also given.
- **Interpretation:** mid shifted towards the side with less size, where the next
  price change is more likely.
- **Edge cases:** the denominator cannot be zero, because a level with no
  quantity is not in the book.
- **Limitations:** uses only the best level. With a one-tick spread it can move at
  most half a tick from mid.

### Weighted imbalance

- **Formula:** the imbalance formula with each level's quantity multiplied by
  `w(d) = 2^(−d / h)`, where `d` is its distance from mid in bps and `h` is
  `weight_half_life_bps` (5). Levels beyond `weight_band_bps` (50) are ignored.
- **Input, units:** order book; −1 to +1.
- **Interpretation:** like imbalance, but nearer liquidity counts for more: a
  level 5 bps away counts half, one 10 bps away a quarter.
- **Edge cases:** empty if the 50 bps band is not fully known.
- **Limitations:** the half-life is a choice, not something estimated from data.

### Cumulative depth

- **Formula:** total quantity from mid out to each distance in `depth_bands_bps`,
  edges included.
- **Input, units:** order book; base asset (such as BTC).
- **Interpretation:** how much could trade before the price moves that far, if
  nothing changed.
- **Edge cases:** if a band reaches past the known part of the book it is marked
  `complete: false` and the quantity is a lower bound.
- **Limitations:** ignores hidden orders, and orders added or pulled in response.

### Liquidity concentration

- **Formula:** split one side of the book, out to `concentration_band_bps` (50),
  into price buckets. With `s` a bucket's share of the quantity, `HHI = Σ s²`.
  The largest bucket and its share are also given.
- **Input, units:** order book; HHI is between `1/n` (even over n buckets) and 1
  (everything in one).
- **Interpretation:** higher means liquidity depends on fewer prices.
- **Edge cases:** empty if the band is not fully known. Empty buckets are not
  counted.
- **Limitations:** depends on bucket width, so compare it over time for one
  symbol, not between symbols. Which individual prices are unusually large is
  the job of [wall detection](#large-walls).

**Bucket width:** the largest of 1, 2 or 5 times a power of ten ticks that is at
most `auto_bucket_bps` (0.5) of the first mid price. It stays fixed for the
session. It came out as $2.00 for BTCUSDT, $0.05 for ETHUSDT and one tick for
SOLUSDT.

## Flow metrics

### Trade flow

- **Formula:** sums and counts of aggregate trades in a window, by aggressor.
  Imbalance is `(buy − sell) / (buy + sell)`.
- **Aggressor:** Binance's `m` flag means the buyer was the maker. So `m = true`
  is an aggressive **sell** and `m = false` an aggressive **buy**.
- **Large trade:** at least `large_trade_multiple` (10) times the mean size over
  the longest window, judged only against earlier trades, once 30 have been seen.
- **Input, units:** trades; base asset, and counts.
- **Interpretation:** who was paying to trade immediately.
- **Edge cases:** mean and imbalance are empty when there are no trades.
- **Limitations:** an aggregate trade is one taker order's fills at one price, so
  an order that swept several prices counts as several trades. Trades missed
  during an outage are absent.

### Order flow imbalance (OFI)

Not the same as order book imbalance: that describes what is resting now, while
OFI describes how the best quotes **changed**.

- **Formula:** for consecutive best quotes 0 and 1 (Cont, Kukanov and Stoikov,
  *The Price Impact of Order Book Events*, 2014):

  ```
  e =  [Pb1 ≥ Pb0]·Qb1 − [Pb1 ≤ Pb0]·Qb0
     − [Pa1 ≤ Pa0]·Qa1 + [Pa1 ≥ Pa0]·Qa0
  ```

  OFI is the sum of `e` over the window. The normalized form divides by the mean
  of `(Qb + Qa) / 2`.
- **Input, units:** the best bid/ask stream, which reports every change; the
  100 ms depth stream would net them. Base asset; the normalized form has no unit.
- **Interpretation:** positive means net buying pressure: bids added or raised, or
  asks removed or raised.
- **Edge cases:** no contribution across a reconnect or a missing side.
- **Limitations:** covers the best price only. In a 20-minute recording its
  10-second value correlated 0.55 (BTC), 0.61 (ETH) and 0.82 (SOL) with the mid
  change over the **same** 10 seconds. That confirms the sign. It says nothing
  about prediction, which has not been tested.

## Rolling statistics

| Statistic | Definition |
|---|---|
| Spread, imbalance (best 10 levels), concentration | Mean (and standard deviation for the first two) of samples taken every 100 ms |
| Realized volatility | `√Σ r²`, with `r = ln(mid₁ / mid₀) × 10000` over 1-second steps |
| Coverage | Share of the window with a valid book |

- **Units:** volatility is in bps over that window. It is not annualized.
- **Edge cases:** no return is measured across an outage or a STALE spell. Low
  coverage means the window rests on little data.
- **Limitations:** at one-second steps, the mid bouncing between two ticks adds
  some volatility that is not real movement.
- **Cost:** each update takes constant time on average. Trade and OFI totals are
  integers, so they cannot drift. Mean and variance use Welford's method and are
  recomputed once per window to remove accumulated rounding error.

## Liquidity events

**Everything in this section is inference.** The feed gives the total quantity at
each price every 100 ms. It never says which order changed, who placed it or why.

### How changes are matched with trades

Trades and depth updates share no common ID. A trade is assigned to the first
depth update whose exchange time is not earlier than the trade's. This was tested
on 8 minutes of recorded data by shifting trade times and measuring how much traded volume
coincided with a reduction at the same price: matching peaked at no shift, at 86%
(BTC), 78% (ETH) and 96% (SOL).

Trades can arrive just after the depth update that contains them (up to 31 ms in
those recordings), so each update waits `holdback_ms` (250) before it is judged.
**Events are therefore about a quarter of a second late.**

For one price bucket over one update, with `ΔQ` the change in displayed quantity
and `V` the volume traded against it, `ΔQ + V` is the net amount added (positive)
or withdrawn (negative) by something other than a trade.

### Two views, and what counts as large

Each symbol is watched in price buckets and at single levels, by two independent
detectors. Every event carries its `bucket_ticks`. The same activity can appear
in both.

Once a second, the size of every bucket within `band_bps` (50) of mid joins a
rolling history of `baseline_s` (300). A size is **significant** above that
history's 95th percentile and **large** above its 99th. `min_qty` adds an
absolute minimum. Percentiles are rounded up by at most 6.25%.

Nothing is reported for the first 30 seconds.

### Large walls

`LARGE_WALL` when a bucket is large, is at least `local_ratio` (3) times the median
of its five nearest non-empty neighbours on each side, and has lasted
`wall_persistence_ms` (2000). `WALL_ENDED` when it falls below half of its peak,
with a cause (below), or `LEFT_BAND` if the price moved away, or `BOOK_LOST` if
synchronization was lost. The last two do not mean the liquidity was withdrawn.

*Limitation:* a wall may be many unrelated orders.

### Additions and withdrawals

`LIQUIDITY_ADDITION` when displayed quantity rose and the net amount added is
significant. `LIQUIDITY_WITHDRAWAL` when displayed quantity fell by a significant
amount. `emptied` says whether the whole bucket went.

| Cause | Share of the reduction that traded |
|---|---|
| `LIKELY_CONSUMED` | 80% or more |
| `LIKELY_CANCELLED` | 20% or less |
| `MIXED` | In between |

*Limitations:* these are likelihoods, not facts. New orders and cancellations
within the same 100 ms cancel out. In the test above, 4–22% of traded volume had no
matching reduction at its price, as happens when a level is refilled at once.

### Possible migration

`POSSIBLE_MIGRATION` when a significant untraded withdrawal and a significant
addition of at least 70% similar size occur on the same side, within
`migration_distance_bps` (5) and `migration_window_ms` (1000).

**Score** is `exp(−λ)`, where `λ` is how many matches at least as close in size and
price a window would contain by coincidence, judging by the previous minute. Only
scores of at least 0.95 are reported.

*Limitation:* **many are still coincidence.** To measure this, additions were
shifted 20 seconds in time, which destroys any real link, and matched again:

| | Reported | Expected by chance |
|---|---|---|
| BTC, single levels | 3244 | 706 (22%) |
| BTC, $2 buckets | 217 | 49 (23%) |
| ETH, single levels | 641 | 145 (23%) |
| ETH, $0.05 buckets | 71 | 12 (17%) |

These counts come from a separate script that repeats the engine's rule; the
engine itself reported 3315 for BTC single levels. The 0.95 threshold was chosen on
that recording. On a later 5-minute recording that played no part in choosing it, the
chance share was 26–30%.

This never shows that the same order, or the same trader, moved.

### Potential spoofing-like pattern

`POTENTIAL_SPOOFING_LIKE_PATTERN` when, at least 3 times in 5 minutes within
10 bps on the same side, large size:

1. appeared (most of it in a single update),
2. fell below half of its peak within 10 seconds,
3. with at most 10% of what left having traded,
4. while mid moved no more than 1 bps, since quotes that follow the price are
   ordinary repricing;

and this happened at least twice as often there as if such episodes were spread
evenly over the band. An area is reported at most once every 30 seconds.

**Score** is the average of four values from 0 to 1. It measures how strongly the
pattern shows, and is **not** a probability of spoofing.

| Feature | Value |
|---|---|
| Size | `peak / threshold − 1`, capped at 1 |
| Brevity | `1 − lifetime / 10 s` |
| Not executed | `1 − traded share / 10%` |
| Clustering | `1 − expected repeats / actual repeats` |

*Limitations:* **this is not evidence of manipulation.** Spoofing is defined by
intent, and public data shows neither intent nor identity. Market makers, hedgers
and arbitrage programs routinely place and cancel large quotes. The pattern was
common in ordinary trading: 74 times in 20 minutes on BTC, 40 on ETH and 4 on SOL.
There is no labelled data here, so its accuracy is unknown.

### Liquidity absorption

`LIQUIDITY_ABSORPTION` when, within 30 seconds and with no pause over 5 seconds,
trades against a bucket total at least what it displayed at the start, are at
least 20% of the aggressive volume on that side over 5 minutes, and at least 70%
of the starting quantity is still displayed. The starting quantity must be at
least the median bucket size.

**Score** is volume traded divided by four times the starting quantity, up to 1.

*Limitations:* shows that liquidity was replenished, not by whom. It is not
evidence of a hidden or institutional order. It is rare: two cases in the 75
symbol-minutes recorded so far, too few to judge its accuracy.

## Outages and refreshes

- **Lost synchronization** ends every open wall as `BOOK_LOST`. The size history is
  kept, but nothing is compared across the gap.
- **A refresh** replaces the book with a verified copy whose known range may
  differ. Levels that drop out are removed silently, not reported as withdrawn.

## Reproducibility

The engine reads no clock and uses no randomness. Checkpoints in a recording
include a hash of every event and all trade and OFI totals, and `obl verify`
compares it. The hash leaves out scores and rolling averages, which are
floating-point. Changing how events are found requires increasing
`kAnalyticsVersion`; older recordings then have only their book checked.

## How this was checked

- Every formula has a test against values worked out by hand. Rolling statistics
  are also compared with direct recalculation on random data.
- A second, deliberately simple Python calculation agreed with the engine on 8,532
  values from the three 20-minute recordings: all book metrics, trade totals and
  OFI. Differences were below 1e-9 or exactly zero. It did not cover rolling means
  or volatility.
- After 40,000 random updates with refreshes and lost events, the detectors' view
  still equalled the real book.
- A 5-minute live capture of three symbols replayed to the same events and totals
  at 90 of 90 checkpoints.
- 40 bugs planted in the C++ analytics and 9 in the Python code. The first round
  missed 10 of the C++ ones; after adding tests and removing two redundant checks,
  all were caught.

The Python comparison, coincidence measurements and planted bugs were one-off
checks and are not in the automated suite. No event type has been checked against
known true cases, because public data has none.
