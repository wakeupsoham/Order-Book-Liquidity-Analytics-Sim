#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <cmath>
#include <map>
#include <random>
#include <stdexcept>

#include "helpers.hpp"
#include "obl/symbol_engine.hpp"

using namespace obl;
using namespace obl::test;
using Catch::Matchers::WithinRel;

namespace {

constexpr MonoNs kMs = 1'000'000;

/// Mid is 1000 ticks, so 1 tick is 10 bps. Bins are 2 ticks, 100 ms columns.
struct Bench {
  Bench() {
    REQUIRE(book.load_snapshot(
        snapshot(1, {level(999, 10), level(998, 20), level(996, 5)}, {level(1'001, 40)})));
    sampler.on_state(&book, true, 0);
  }
  void set(MonoNs ms, Side side, std::vector<Level> levels) {
    sampler.advance(ms * kMs);
    std::vector<LevelDelta> deltas;
    for (const Level& l : levels) {
      deltas.push_back({side, l.price, l.qty.v - book.quantity_at(side, l.price).v});
    }
    const UpdateId id = book.last_update_id() + 1;
    REQUIRE(book.apply(side == Side::Bid ? diff(id, id, levels) : diff(id, id, {}, levels)));
    sampler.on_change(book, deltas, ms * kMs);
  }
  std::vector<HeatmapColumn> until(MonoNs ms) {
    sampler.advance(ms * kMs);
    return sampler.take_columns();
  }
  static HeatmapConfig config() { return {100, 20.0, 50.0}; }

  OrderBook book;
  HeatmapSampler sampler{config()};
};

float row(const std::vector<float>& values, const HeatmapSide& side, std::int64_t bin) {
  return values.at(static_cast<std::size_t>(bin - side.first_bin));
}

}  // namespace

TEST_CASE("a steady book fills its price bins", "[heatmap]") {
  Bench b;
  const auto columns = b.until(100);
  REQUIRE(columns.size() == 1);
  const HeatmapColumn& c = columns[0];
  CHECK(c.bin_ticks == 2);
  CHECK(c.start == 0);
  CHECK(c.end == 100 * kMs);
  CHECK(c.best_bid == PriceTicks{999});
  CHECK(c.best_ask == PriceTicks{1'001});
  // The band is 995 to 1005, bins 497 to 502. Prices 998 and 999 share bin 499.
  CHECK(c.bids.first_bin == 497);
  CHECK(c.bids.average == std::vector<float>{0.0F, 5.0F, 30.0F});
  CHECK(c.bids.peak == c.bids.average);
  CHECK(c.asks.first_bin == 500);
  CHECK(c.asks.average == std::vector<float>{40.0F, 0.0F, 0.0F});
}

TEST_CASE("averages are weighted by time and peaks keep brief size", "[heatmap]") {
  Bench b;
  b.set(20, Side::Bid, {level(996, 105)});  // 5 for 20 ms, 105 for 10 ms, 0 for 70 ms
  b.set(30, Side::Bid, {level(996, 0)});
  auto columns = b.until(200);
  REQUIRE(columns.size() == 2);
  CHECK_THAT(row(columns[0].bids.average, columns[0].bids, 498), WithinRel(11.5F));
  CHECK(row(columns[0].bids.peak, columns[0].bids, 498) == 105.0F);
  CHECK(row(columns[1].bids.average, columns[1].bids, 498) == 0.0F);  // not carried over
  CHECK(row(columns[1].bids.peak, columns[1].bids, 498) == 0.0F);
  CHECK(row(columns[1].bids.average, columns[1].bids, 499) == 30.0F);
}

TEST_CASE("size moving within a bin is not counted twice", "[heatmap]") {
  Bench b;
  b.set(50, Side::Bid, {level(998, 30), level(999, 0)});
  const auto columns = b.until(100);
  CHECK(row(columns[0].bids.peak, columns[0].bids, 499) == 30.0F);
}

TEST_CASE("losing the book leaves a gap, not an empty column", "[heatmap]") {
  Bench b;
  b.sampler.advance(130 * kMs);
  b.sampler.on_state(nullptr, false, 130 * kMs);
  b.sampler.advance(500 * kMs);
  b.sampler.on_state(&b.book, true, 510 * kMs);
  const auto columns = b.until(600);
  REQUIRE(columns.size() == 3);
  CHECK(columns[1].start == 100 * kMs);
  CHECK(columns[1].end == 130 * kMs);  // cut short, and averaged over 30 ms
  CHECK(row(columns[1].bids.average, columns[1].bids, 499) == 30.0F);
  CHECK(columns[2].start == 510 * kMs);
  CHECK(columns[2].end == 600 * kMs);
  CHECK(columns[2].index == 2);
}

TEST_CASE("rows beyond the known book are unknown, not empty", "[heatmap]") {
  OrderBook book;
  REQUIRE(book.load_snapshot(
      snapshot(1, {level(999, 10), level(998, 20)}, {level(1'001, 40), level(1'002, 4)}, 2)));
  HeatmapSampler sampler{Bench::config()};
  sampler.on_state(&book, true, 0);
  sampler.advance(100 * kMs);
  const auto columns = sampler.take_columns();
  REQUIRE(columns.size() == 1);
  CHECK(std::isnan(row(columns[0].bids.average, columns[0].bids, 498)));  // below 998
  CHECK(row(columns[0].bids.average, columns[0].bids, 499) == 30.0F);
  CHECK(std::isnan(row(columns[0].asks.peak, columns[0].asks, 501)));  // 1003 is unknown
}

TEST_CASE("a column reports the best prices at its end", "[heatmap]") {
  Bench b;
  b.set(50, Side::Ask, {level(1'001, 0), level(1'002, 7)});
  const auto columns = b.until(100);
  CHECK(columns[0].best_bid == PriceTicks{999});
  CHECK(columns[0].best_ask == PriceTicks{1'002});
}

TEST_CASE("a row returning to the band brings no history with it", "[heatmap]") {
  Bench b;
  b.set(20, Side::Bid, {level(990, 50)});  // below the band, which ends at 995
  b.set(50, Side::Bid, {level(990, 10)});
  b.set(150, Side::Bid, {level(999, 0), level(998, 0), level(996, 0)});
  b.set(150, Side::Ask, {level(994, 3)});  // the band is now 987 to 997
  const auto columns = b.until(200);
  REQUIRE(columns.size() == 2);
  CHECK(row(columns[1].bids.average, columns[1].bids, 495) == 10.0F);
  CHECK(row(columns[1].bids.peak, columns[1].bids, 495) == 10.0F);
}

TEST_CASE("a refresh changes which rows are known", "[heatmap]") {
  SyncConfig sync;
  sync.min_coverage_bps = 1.0;
  sync.refresh_interval = 1'000 * kMs;
  // Bins are 10 ticks high and the band is 9900 to 10100.
  SymbolEngine engine{sync, AnalyticsConfig{}, HeatmapConfig{100, 10.0, 100.0}};
  std::vector<Level> bids;
  std::vector<Level> asks;
  for (std::int64_t i = 1; i <= 90; ++i) {
    bids.push_back(level(10'000 - i, 1));
    asks.push_back(level(10'000 + i, 1));
  }
  std::optional<SnapshotAction> request;
  const auto handle = [&](const Step& step) {
    for (const auto& action : step.actions) {
      if (const auto* s = std::get_if<SnapshotAction>(&action)) request = *s;
    }
  };
  MonoNs now = 1'000 * kMs;
  UpdateId id = 1;
  const auto depth = [&] {
    ++id;
    handle(engine.on_depth({id, id, now / 1'000, {}, {}}, now));
  };
  const Step started = engine.start(now);
  handle(engine.on_connected(std::get<ConnectAction>(started.actions.at(0)).conn_id, now));
  depth();
  handle(engine.on_snapshot(std::exchange(request, std::nullopt).value().request_id,
                            {id, 5'000, bids, asks}, now));
  depth();
  REQUIRE(engine.sync().valid());
  while (!request && now < 10'000 * kMs) {
    now += 50 * kMs;
    handle(engine.on_tick(now));
    depth();
  }
  REQUIRE(request);
  const auto before = engine.take_heatmap_columns().back();
  CHECK(row(before.bids.average, before.bids, 995) == 10.0F);

  bids.resize(20);
  asks.resize(20);
  handle(engine.on_snapshot(request->request_id, {id, 20, bids, asks}, now));
  depth();
  REQUIRE(engine.sync().stats().refreshes_ok == 1);
  now += 200 * kMs;
  handle(engine.on_tick(now));
  const auto after = engine.take_heatmap_columns().back();
  CHECK(row(after.bids.average, after.bids, 999) == 10.0F);
  CHECK(std::isnan(row(after.bids.average, after.bids, 995)));  // no longer known
}

TEST_CASE("bad heat map settings are refused", "[heatmap]") {
  CHECK_THROWS_AS(HeatmapSampler(HeatmapConfig{0, 1.0, 50.0}), std::invalid_argument);
  CHECK_THROWS_AS(HeatmapSampler(HeatmapConfig{250, 0.0, 50.0}), std::invalid_argument);
  CHECK_THROWS_AS(HeatmapSampler(HeatmapConfig{250, 0.001, 50.0}), std::invalid_argument);
}

TEST_CASE("columns match a direct calculation from every book state", "[heatmap][property]") {
  std::mt19937_64 rng{99};
  // 10 bps bins at mid 10000 are 10 ticks high; the band is 9900 to 10100.
  SymbolEngine engine{SyncConfig{}, AnalyticsConfig{}, HeatmapConfig{250, 10.0, 100.0}};
  using Sides = std::pair<std::map<std::int64_t, double>, std::map<std::int64_t, double>>;
  struct State {
    MonoNs from;
    std::optional<Sides> bins;
  };
  std::vector<State> states;
  std::vector<HeatmapColumn> columns;
  MonoNs now = 5'000 * kMs;
  UpdateId id = 10;
  std::uint64_t conn = 0;
  std::optional<std::uint64_t> request;
  const auto handle = [&](const Step& step) {
    for (const auto& action : step.actions) {
      if (const auto* c = std::get_if<ConnectAction>(&action)) conn = c->conn_id;
      if (const auto* s = std::get_if<SnapshotAction>(&action)) request = s->request_id;
    }
    State state{now, std::nullopt};
    if (const OrderBook* book = engine.sync().live_book()) {
      state.bins.emplace();
      for (const auto& [p, q] : book->bids()) {
        state.bins->first[p.v / 10] += static_cast<double>(q.v);
      }
      for (const auto& [p, q] : book->asks()) {
        state.bins->second[p.v / 10] += static_cast<double>(q.v);
      }
    }
    states.push_back(state);
    for (auto& c : engine.take_heatmap_columns()) columns.push_back(std::move(c));
  };
  const auto pick = [&](std::int64_t n) {
    return static_cast<std::int64_t>(rng() % static_cast<std::uint64_t>(n));
  };
  const auto connect = [&] {
    handle(engine.on_connected(conn, now));
    ++id;
    handle(engine.on_depth({id, id, now / 1'000, {}, {}}, now));
    std::vector<Level> bids;
    std::vector<Level> asks;
    for (std::int64_t i = 1; i <= 150; ++i) {
      bids.push_back(level(10'000 - i, 1 + pick(50)));
      asks.push_back(level(10'000 + i, 1 + pick(50)));
    }
    handle(engine.on_snapshot(request.value(), {id, 5'000, bids, asks}, now));
  };
  handle(engine.start(now));
  connect();
  for (int i = 0; i < 4'000; ++i) {
    now += (5 + pick(60)) * kMs;
    if (i % 900 == 899) {
      handle(engine.on_disconnected(conn, now));
      now += 1'500 * kMs;
      handle(engine.on_tick(now));
      connect();
    } else if (i % 700 == 699) {
      now += 2'500 * kMs;  // long enough to go STALE
      handle(engine.on_tick(now));
    }
    ++id;
    handle(engine.on_depth({id, id, now / 1'000,
                            {level(9'999 - pick(140), pick(80)), level(9'999 - pick(140), pick(80))},
                            {level(10'001 + pick(140), pick(80))}},
                           now));
  }
  REQUIRE(columns.size() > 400);

  std::size_t s = 0;
  std::uint32_t index = 0;
  MonoNs covered = 0;
  for (const HeatmapColumn& c : columns) {
    REQUIRE(c.index == index++);
    while (s + 1 < states.size() && states[s + 1].from <= c.start) ++s;
    std::map<std::int64_t, std::pair<double, double>> expected[2];  // bin -> area, peak
    for (std::size_t k = s; k < states.size() && states[k].from < c.end; ++k) {
      const MonoNs from = std::max(c.start, states[k].from);
      const MonoNs to = k + 1 < states.size() ? std::min(c.end, states[k + 1].from) : c.end;
      if (to <= from) continue;  // replaced at the same instant
      REQUIRE(states[k].bins);   // a column never covers time without a LIVE book
      for (int side = 0; side < 2; ++side) {
        for (const auto& [bin, q] : side == 0 ? states[k].bins->first : states[k].bins->second) {
          auto& [area, peak] = expected[side][bin];
          area += q * static_cast<double>(to - from);
          peak = std::max(peak, q);
        }
      }
    }
    for (int side = 0; side < 2; ++side) {
      const HeatmapSide& got = side == 0 ? c.bids : c.asks;
      for (std::size_t r = 0; r < got.average.size(); ++r) {
        const auto [area, peak] = expected[side][got.first_bin + static_cast<std::int64_t>(r)];
        const double average = area / static_cast<double>(c.end - c.start);
        REQUIRE(std::abs(static_cast<double>(got.average[r]) - average) <= 1e-4 * (1 + average));
        REQUIRE(static_cast<double>(got.peak[r]) == peak);
      }
      // Whatever lies in the band but was not sent must have been empty.
      for (const auto& [bin, value] : expected[side]) {
        const double mid = static_cast<double>(c.best_bid.v + c.best_ask.v) / 2.0;
        if (bin * 10 < band_limit(Side::Bid, mid, 100.0).v ||
            bin * 10 > band_limit(Side::Ask, mid, 100.0).v) {
          continue;
        }
        REQUIRE(bin >= got.first_bin);
        REQUIRE(bin < got.first_bin + static_cast<std::int64_t>(got.average.size()));
      }
    }
    covered += c.end - c.start;
  }
  // Every LIVE moment up to the last column is covered.
  MonoNs live = 0;
  for (std::size_t k = 0; k + 1 < states.size() && states[k].from < columns.back().end; ++k) {
    if (states[k].bins) live += std::min(states[k + 1].from, columns.back().end) - states[k].from;
  }
  CHECK(covered == live);
}
