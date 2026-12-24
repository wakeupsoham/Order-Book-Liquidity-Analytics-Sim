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
using Catch::Matchers::WithinAbs;
using Catch::Matchers::WithinRel;

namespace {

constexpr MonoNs kMs = 1'000'000;

/// Drives a whole symbol engine and answers its snapshot requests.
struct Rig {
  explicit Rig(AnalyticsConfig c = {}, SyncConfig s = {}) : engine{s, c} {
    handle(engine.start(now));
    connect();
  }

  void connect() {
    handle(engine.on_connected(conn, now));
    depth({}, {});
    answer();
    depth({}, {});  // the snapshot is used once an event continues from it
  }
  void handle(const Step& step) {
    for (const auto& action : step.actions) {
      if (const auto* c = std::get_if<ConnectAction>(&action)) conn = c->conn_id;
      if (const auto* s = std::get_if<SnapshotAction>(&action)) request = s->request_id;
    }
  }
  void answer() {
    if (!request) return;
    const auto id = *std::exchange(request, std::nullopt);
    std::vector<Level> b;
    std::vector<Level> a;
    for (const auto& [p, q] : bids) b.push_back(level(p, q));
    for (const auto& [p, q] : asks) a.push_back(level(p, q));
    std::ranges::reverse(b);
    if (b.size() > limit) b.resize(limit);
    if (a.size() > limit) a.resize(limit);
    handle(engine.on_snapshot(id, {last_id, limit, b, a}, now));
  }
  void depth(std::vector<Level> b, std::vector<Level> a) {
    for (const Level& l : b) put(bids, l);
    for (const Level& l : a) put(asks, l);
    ++last_id;
    handle(engine.on_depth({last_id, last_id, now / 1'000, std::move(b), std::move(a)}, now));
  }
  void tick(MonoNs ms = 100) {
    now += ms * kMs;
    handle(engine.on_tick(now));
  }
  static void put(std::map<std::int64_t, std::int64_t>& side, const Level& l) {
    if (l.qty.v == 0) {
      side.erase(l.price.v);
    } else {
      side[l.price.v] = l.qty.v;
    }
  }

  MonoNs now = 1'000'000'000'000;
  std::map<std::int64_t, std::int64_t> bids{{9'999, 10}, {9'998, 20}};
  std::map<std::int64_t, std::int64_t> asks{{10'001, 10}, {10'002, 20}};
  UpdateId last_id = 100;
  std::size_t limit = 5'000;
  std::uint64_t conn = 0;
  std::optional<std::uint64_t> request;
  SymbolEngine engine;
};

AnalyticsConfig single_window(std::int64_t seconds) {
  AnalyticsConfig c;
  c.windows_s = {seconds};
  c.rolling_levels = 1;
  return c;
}

}  // namespace

TEST_CASE("metrics exist only while the book is live", "[analytics]") {
  Rig rig;
  REQUIRE(rig.engine.sync().valid());
  CHECK(rig.engine.metrics().book);
  rig.engine.on_disconnected(rig.conn, rig.now);
  CHECK_FALSE(rig.engine.metrics().book);
  CHECK_FALSE(rig.engine.metrics().bid_concentration);
}

TEST_CASE("a stale book gives no metrics and no samples", "[analytics]") {
  Rig rig{single_window(60)};
  for (int i = 0; i < 100; ++i) rig.tick();  // 10 s without data; stale after 2 s
  REQUIRE(rig.engine.sync().state() == SyncState::Stale);
  const AnalyticsSnapshot m = rig.engine.metrics();
  CHECK_FALSE(m.book);
  CHECK_THAT(m.windows[0].coverage, WithinAbs(2.0 / 60.0, 0.005));
}

TEST_CASE("realized volatility matches a worked path", "[analytics]") {
  Rig rig{single_window(60)};
  // Mid goes 10000 -> 10001 -> 10000, one step per second.
  for (const int step : {0, 1, 0}) {
    if (step == 1) {
      rig.depth({level(10'000, 10), level(9'999, 0)}, {level(10'001, 0), level(10'002, 20)});
    } else {
      rig.depth({level(10'000, 0), level(9'999, 10)}, {level(10'001, 10)});
    }
    for (int i = 0; i < 10; ++i) rig.tick();
  }
  const double r = std::log(10'001.0 / 10'000.0) * 1e4;
  CHECK_THAT(rig.engine.metrics().windows[0].realized_vol_bps.value(),
             WithinRel(std::sqrt(2.0) * r, 1e-9));
}

TEST_CASE("ticks that jitter neither skip nor double samples", "[analytics]") {
  Rig rig{single_window(10)};
  for (int i = 0; i < 200; ++i) {
    rig.now += (i % 2 == 0 ? 103 : 97) * kMs;
    rig.depth({}, {});
    rig.handle(rig.engine.on_tick(rig.now));
  }
  CHECK_THAT(rig.engine.metrics().windows[0].coverage, WithinAbs(1.0, 0.011));
}

TEST_CASE("an outage is not mistaken for a price move", "[analytics]") {
  Rig rig{single_window(60)};
  for (int i = 0; i < 20; ++i) rig.tick();
  rig.handle(rig.engine.on_disconnected(rig.conn, rig.now));
  rig.bids = {{10'999, 10}};
  rig.asks = {{11'001, 10}};
  rig.last_id += 500;
  for (int i = 0; i < 20 && !rig.engine.sync().valid(); ++i) {
    rig.tick(1'000);
    rig.connect();
  }
  REQUIRE(rig.engine.sync().valid());
  for (int i = 0; i < 15; ++i) rig.tick();
  CHECK(rig.engine.metrics().windows[0].realized_vol_bps.value() == 0.0);
}

TEST_CASE("a silent spell is not mistaken for one step's return", "[analytics]") {
  Rig rig{single_window(60)};
  for (int i = 0; i < 100; ++i) rig.tick();
  REQUIRE(rig.engine.sync().state() == SyncState::Stale);
  rig.depth({level(9'999, 0), level(9'998, 0), level(9'000, 10)}, {});
  REQUIRE(rig.engine.sync().valid());
  for (int i = 0; i < 15; ++i) rig.tick();
  CHECK(rig.engine.metrics().windows[0].realized_vol_bps.value() == 0.0);
}

TEST_CASE("order flow imbalance does not span a reconnect", "[analytics]") {
  Rig rig{single_window(60)};
  rig.engine.on_quote({level(100, 50), level(101, 40)}, rig.now);
  rig.engine.on_quote({level(100, 60), level(101, 40)}, rig.now);
  CHECK(rig.engine.metrics().windows[0].ofi.ofi == 10);
  rig.engine.on_connected(rig.conn + 1, rig.now);
  rig.engine.on_quote({level(200, 500), level(201, 40)}, rig.now);
  CHECK(rig.engine.metrics().windows[0].ofi.ofi == 10);
  rig.engine.on_quote({std::nullopt, level(201, 40)}, rig.now);  // one side missing
  rig.engine.on_quote({level(200, 900), level(201, 40)}, rig.now);
  CHECK(rig.engine.metrics().windows[0].ofi.ofi == 10);
}

TEST_CASE("large trades are judged against earlier ones", "[analytics]") {
  AnalyticsConfig c = single_window(60);
  c.large_trade_min_history = 5;
  c.large_trade_multiple = 10.0;
  Rig rig{c};
  const auto trade = [&](std::int64_t qty) {
    rig.engine.on_trade({PriceTicks{10'001}, QtyLots{qty}, rig.now / 1'000, false}, rig.now);
    return rig.engine.metrics().windows[0].trades.large_count;
  };
  CHECK(trade(1) == 0);
  CHECK(trade(1'000) == 0);  // too little history to call it large
  for (int i = 0; i < 3; ++i) CHECK(trade(1) == 0);
  CHECK(trade(2'007) == 0);  // mean is 200.8, so the bar is 2008
  CHECK(trade(5'100) == 1);  // mean is 501.83
  CHECK(trade(0) == 1);      // refused
  CHECK(rig.engine.analytics().trades_rejected() == 1);
}

TEST_CASE("bucket widths are chosen from the price", "[analytics]") {
  CHECK(round_step(0.3) == 1);
  CHECK(round_step(1.99) == 1);
  CHECK(round_step(4.9) == 2);
  CHECK(round_step(7.8) == 5);
  CHECK(round_step(243.0) == 200);
  CHECK(round_step(1'000.0) == 1'000);
  // At mid 10000, half a basis point is half a tick: both widths come out as 1.
  Rig rig;
  CHECK(rig.engine.metrics().detectors.size() == 1);
}

TEST_CASE("bad analytics settings are refused", "[analytics]") {
  AnalyticsConfig c;
  c.windows_s = {};
  CHECK_THROWS_AS(SymbolEngine({}, c), std::invalid_argument);
  c = {};
  c.bucket_ticks = {-1};
  CHECK_THROWS_AS(SymbolEngine({}, c), std::invalid_argument);
}

TEST_CASE("detectors track the real book through refreshes and outages", "[analytics][property]") {
  std::mt19937_64 rng{2'024};
  AnalyticsConfig c;
  c.bucket_ticks = {1, 7};
  c.detector.warmup_s = 5;
  Rig rig{c};
  std::uniform_int_distribution<std::int64_t> offset{1, 40};
  std::uniform_int_distribution<std::int64_t> qty{0, 60};
  std::int64_t mid = 10'000;
  int refreshes = 0;
  int outages = 0;
  int checks = 0;
  std::size_t events = 0;
  const auto run = [&] {
    for (int step = 0; step < 40'000; ++step) {
      if (rng() % 50 == 0) mid += rng() % 2 == 0 ? 1 : -1;
      std::vector<Level> b;
      std::vector<Level> a;
      // Clear anything the mid has crossed, then change a few levels.
      for (const auto& [p, q] : rig.bids) if (p >= mid) b.push_back(level(p, 0));
      for (const auto& [p, q] : rig.asks) if (p <= mid) a.push_back(level(p, 0));
      b.push_back(level(mid - 1, 1 + qty(rng)));
      a.push_back(level(mid + 1, 1 + qty(rng)));
      const std::int64_t p = mid - 1 - offset(rng);
      b.push_back(level(p, qty(rng)));
      b.push_back(level(p, qty(rng)));  // a repeated price: the last one counts
      a.push_back(level(mid + 1 + offset(rng), qty(rng)));
      if (rng() % 3 == 0) {
        rig.engine.on_trade({PriceTicks{mid - 1}, QtyLots{1 + qty(rng)}, rig.now / 1'000, true},
                            rig.now);
      }
      if (rng() % 4'000 == 0) {
        rig.last_id += 5;  // lose events
        ++outages;
      }
      rig.depth(b, a);
      rig.tick();
      if (rig.request && rng() % 3 == 0) {
        // Deliver changes while the request is in flight half of the time.
        const auto before = rig.engine.sync().stats().refreshes_ok;
        rig.answer();
        refreshes += rig.engine.sync().stats().refreshes_ok != before;
      }
      events += rig.engine.take_events().size();
      if (step % 100 != 0 || !rig.engine.sync().valid()) continue;
      for (int i = 0; i < 4; ++i) rig.tick();  // let everything held back finish
      if (!rig.engine.sync().valid()) continue;
      const OrderBook& book = *rig.engine.sync().live_book();
      for (const LiquidityDetector& d : rig.engine.analytics().detectors()) {
        REQUIRE(d.stats().view_errors == 0);
        for (const Side side : {Side::Bid, Side::Ask}) {
          for (const Level& l : book.aggregate(side, PriceTicks{d.bucket_ticks()}, 1'000)) {
            REQUIRE(d.bucket_qty(side, l.price) == l.qty);
          }
        }
        ++checks;
      }
    }
  };
  run();
  CHECK(refreshes > 3);
  CHECK(outages > 3);
  CHECK(checks > 500);
  CHECK(events > 100);
}

TEST_CASE("levels that a refresh drops leave the detector's view", "[analytics]") {
  SyncConfig sync;
  sync.min_coverage_bps = 1.0;
  Rig rig{{}, sync};
  std::vector<Level> b;
  for (std::int64_t i = 3; i <= 60; ++i) b.push_back(level(10'000 - i, 10));
  rig.depth(b, {});
  rig.limit = 20;
  while (rig.engine.sync().stats().refreshes_ok == 0 && rig.now < 1'700'000'000'000) {
    rig.depth({}, {});
    rig.tick();
    rig.answer();
  }
  REQUIRE(rig.engine.sync().stats().refreshes_ok == 1);
  const LiquidityDetector& d = rig.engine.analytics().detectors().front();
  CHECK(d.bucket_qty(Side::Bid, PriceTicks{9'985}) == QtyLots{10});
  CHECK(d.bucket_qty(Side::Bid, PriceTicks{9'945}) == QtyLots{0});  // no longer known
  CHECK(rig.engine.take_events().empty());
}

TEST_CASE("the same inputs give the same events and metrics", "[analytics][property]") {
  const auto run = [](std::uint64_t seed) {
    std::mt19937_64 rng{seed};
    AnalyticsConfig c;
    c.detector.warmup_s = 5;
    Rig rig{c};
    for (int i = 0; i < 3'000; ++i) {
      const auto p = static_cast<std::int64_t>(rng() % 30);
      rig.depth({level(9'999 - p, static_cast<std::int64_t>(1 + rng() % 90))}, {});
      rig.engine.on_trade({PriceTicks{9'999}, QtyLots{static_cast<std::int64_t>(1 + rng() % 9)},
                           rig.now / 1'000, true},
                          rig.now);
      rig.tick();
    }
    const auto m = rig.engine.metrics();
    return std::tuple{rig.engine.analytics().digest(), rig.engine.take_events().size(),
                      m.windows[1].realized_vol_bps, m.windows[1].imbalance_mean,
                      m.book->weighted_imbalance};
  };
  const auto a = run(1);
  CHECK(std::get<1>(a) > 0);
  CHECK(a == run(1));
  CHECK(std::get<0>(a) != std::get<0>(run(2)));
}
