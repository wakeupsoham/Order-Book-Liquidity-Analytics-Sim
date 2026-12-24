#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <stdexcept>
#include <vector>

#include "helpers.hpp"
#include "obl/detector.hpp"

using namespace obl;
using namespace obl::test;
using Catch::Matchers::WithinAbs;

namespace {

/// A quiet book with 10 lots on every level and mid 10000, so 1 tick is 1 bp.
/// Anything of 50 lots or more is both significant and large.
struct Scenario {
  explicit Scenario(std::int64_t bucket = 1, DetectorConfig c = config()) : detector{c, bucket} {
    std::vector<Level> bids;
    std::vector<Level> asks;
    for (std::int64_t i = 1; i <= 100; ++i) {
      bids.push_back(level(10'000 - i, 10));
      asks.push_back(level(10'000 + i, 10));
    }
    REQUIRE(book.load_snapshot(snapshot(1, bids, asks)));
    detector.reset(book);
    wait(3'000);  // finish warming up
    REQUIRE(detector.large_qty());
    REQUIRE(detector.take_events().empty());
  }

  static DetectorConfig config() {
    DetectorConfig c;
    c.warmup_s = 2;
    c.min_qty = 50;
    c.migration_baseline_ms = 2'000;
    return c;
  }

  /// One 100 ms depth interval that sets a level's quantity.
  void set(Side side, std::int64_t price, std::int64_t qty) { set({{side, price, qty}}); }
  struct Change {
    Side side;
    std::int64_t price;
    std::int64_t qty;
  };
  void set(const std::vector<Change>& changes) {
    ms += 100;
    DepthDiff d = diff(book.last_update_id() + 1, book.last_update_id() + 1);
    std::vector<LevelDelta> deltas;
    for (const Change& c : changes) {
      (c.side == Side::Bid ? d.bids : d.asks).push_back(level(c.price, c.qty));
      deltas.push_back({c.side, PriceTicks{c.price},
                        c.qty - book.quantity_at(c.side, PriceTicks{c.price}).v});
    }
    REQUIRE(book.apply(d));
    detector.on_change(deltas, mid, ms * 1'000, ms * 1'000'000);
    detector.advance(ms * 1'000'000);
  }
  /// Quiet intervals.
  void wait(std::int64_t duration_ms) {
    for (std::int64_t t = 0; t < duration_ms; t += 100) set(std::vector<Change>{});
  }
  /// A trade inside the interval that the next set() or wait() closes.
  void trade(Side resting, std::int64_t price, std::int64_t qty) {
    detector.on_trade({PriceTicks{price}, QtyLots{qty}, ms * 1'000 + 50'000, resting == Side::Bid});
  }
  /// Everything found so far, once the holdback has passed.
  std::vector<LiquidityEvent> events() {
    wait(500);
    return detector.take_events();
  }
  std::vector<LiquidityEvent> events(EventType type) {
    std::vector<LiquidityEvent> out;
    for (const LiquidityEvent& e : events()) {
      if (e.type == type) out.push_back(e);
    }
    return out;
  }

  OrderBook book;
  LiquidityDetector detector;
  std::int64_t ms = 1'000'000;
  double mid = 10'000.0;
};

}  // namespace

TEST_CASE("ordinary changes raise nothing", "[detector]") {
  Scenario s;
  for (std::int64_t i = 0; i < 50; ++i) s.set(Side::Bid, 9'999 - i % 7, 10 + i % 40);
  CHECK(s.events().empty());
}

TEST_CASE("an addition is reported once its holdback passes", "[detector]") {
  Scenario s;
  s.set(Side::Bid, 9'990, 80);
  CHECK(s.detector.take_events().empty());
  const auto events = s.events();
  REQUIRE(events.size() == 1);
  CHECK(events[0].type == EventType::LiquidityAddition);
  CHECK(events[0].side == Side::Bid);
  CHECK(events[0].price == PriceTicks{9'990});
  CHECK(events[0].qty == QtyLots{70});
  CHECK(events[0].remaining == QtyLots{80});
  CHECK(events[0].threshold == QtyLots{50});
  CHECK(events[0].at_us == (s.ms - 500) * 1'000);
}

TEST_CASE("a withdrawal's cause depends on how much of it traded", "[detector]") {
  const auto [traded, cause] = GENERATE_COPY(table<std::int64_t, Cause>(
      {{0, Cause::LikelyCancelled}, {16, Cause::LikelyCancelled}, {17, Cause::Mixed},
       {63, Cause::Mixed}, {64, Cause::LikelyConsumed}, {80, Cause::LikelyConsumed}}));
  Scenario s;
  s.set(Side::Ask, 10'005, 80);
  (void)s.events();
  if (traded > 0) s.trade(Side::Ask, 10'005, traded);
  s.set(Side::Ask, 10'005, 0);
  const auto events = s.events(EventType::LiquidityWithdrawal);
  REQUIRE(events.size() == 1);
  CHECK(events[0].qty == QtyLots{80});
  CHECK(events[0].executed == QtyLots{traded});
  CHECK(events[0].emptied);
  CHECK(events[0].cause == cause);
}

TEST_CASE("a partial reduction is not a removal", "[detector]") {
  Scenario s;
  s.set(Side::Bid, 9'990, 200);
  (void)s.events();
  s.set(Side::Bid, 9'990, 140);
  const auto events = s.events(EventType::LiquidityWithdrawal);
  REQUIRE(events.size() == 1);
  CHECK_FALSE(events[0].emptied);
  CHECK(events[0].remaining == QtyLots{140});
}

TEST_CASE("trades only explain their own side, price and interval", "[detector]") {
  Scenario s;
  s.set(Side::Bid, 9'995, 80);
  (void)s.events();
  s.trade(Side::Bid, 9'994, 80);  // another price
  s.trade(Side::Ask, 9'995, 80);  // another side
  SECTION("same interval, wrong place") {}
  SECTION("right place, earlier interval") {
    s.trade(Side::Bid, 9'995, 80);
    s.wait(100);
  }
  s.set(Side::Bid, 9'995, 0);
  const auto events = s.events(EventType::LiquidityWithdrawal);
  REQUIRE(events.size() == 1);
  CHECK(events[0].cause == Cause::LikelyCancelled);
}

TEST_CASE("a trade that arrives after its depth update still counts", "[detector]") {
  Scenario s;
  s.set(Side::Bid, 9'995, 80);
  (void)s.events();
  s.set(Side::Bid, 9'995, 0);
  // Exchange time falls inside the interval that was just closed.
  s.detector.on_trade({PriceTicks{9'995}, QtyLots{80}, s.ms * 1'000 - 1, true});
  const auto events = s.events(EventType::LiquidityWithdrawal);
  REQUIRE(events.size() == 1);
  CHECK(events[0].cause == Cause::LikelyConsumed);
  CHECK(s.detector.stats().trades_late == 0);
}

TEST_CASE("replenishment during a trade counts as an addition", "[detector]") {
  Scenario s;
  s.trade(Side::Bid, 9'999, 60);
  s.set(Side::Bid, 9'999, 11);  // 60 traded and yet it grew by 1
  const auto events = s.events(EventType::LiquidityAddition);
  REQUIRE(events.size() == 1);
  CHECK(events[0].qty == QtyLots{61});
  CHECK(events[0].executed == QtyLots{60});
}

TEST_CASE("a wall is announced after persisting and closed when it goes", "[detector]") {
  Scenario s;
  s.set(Side::Bid, 9'990, 100);
  s.wait(1'500);
  CHECK(s.detector.walls().empty());
  s.wait(900);
  REQUIRE(s.detector.walls().size() == 1);
  CHECK(s.detector.walls()[0].qty == QtyLots{100});
  s.set(Side::Bid, 9'990, 60);  // still above half of its peak
  auto walls = s.events(EventType::LargeWall);
  REQUIRE(walls.size() == 1);
  CHECK(walls[0].duration_us == 2'000'000);
  REQUIRE(s.detector.walls().size() == 1);
  s.set(Side::Bid, 9'990, 40);
  const auto ended = s.events(EventType::WallEnded);
  REQUIRE(ended.size() == 1);
  CHECK(ended[0].qty == QtyLots{100});
  CHECK(ended[0].remaining == QtyLots{40});
  CHECK(ended[0].cause == Cause::LikelyCancelled);
  CHECK(s.detector.walls().empty());
}

TEST_CASE("size that matches its neighbours is not a wall", "[detector]") {
  Scenario s;
  std::vector<Scenario::Change> all;
  for (std::int64_t p = 9'980; p < 10'000; ++p) all.push_back({Side::Bid, p, 100});
  s.set(all);
  s.wait(3'000);
  CHECK(s.detector.walls().empty());
}

TEST_CASE("a wall left behind by the price is not called withdrawn", "[detector]") {
  Scenario s;
  s.set(Side::Bid, 9'955, 100);
  s.wait(2'500);
  (void)s.events();
  s.mid = 10'010.0;  // 55 bps away now, outside the 50 bps band
  const auto events = s.events();
  REQUIRE(events.size() == 1);
  CHECK(events[0].type == EventType::WallEnded);
  CHECK(events[0].cause == Cause::LeftBand);
  CHECK_FALSE(events[0].emptied);
}

TEST_CASE("losing the book ends walls without claiming a withdrawal", "[detector]") {
  Scenario s;
  s.set(Side::Bid, 9'990, 100);
  s.wait(2'500);
  (void)s.events();
  s.detector.lose_book();
  const auto events = s.detector.take_events();
  REQUIRE(events.size() == 1);
  CHECK(events[0].type == EventType::WallEnded);
  CHECK(events[0].cause == Cause::BookLost);
  s.detector.lose_book();
  CHECK(s.detector.take_events().empty());

  // A smaller book afterwards is a new start, not a set of withdrawals.
  REQUIRE(s.book.load_snapshot(snapshot(900, {level(9'999, 10)}, {level(10'001, 10)})));
  s.detector.reset(s.book);
  CHECK(s.events().empty());
  CHECK(s.detector.large_qty());  // the size baseline survived
}

TEST_CASE("a refresh that drops far levels raises nothing", "[detector]") {
  Scenario s;
  s.set(Side::Bid, 9'990, 45);  // still held back when the refresh lands
  std::vector<Level> bids;
  std::vector<Level> asks;
  for (std::int64_t i = 1; i <= 60; ++i) {
    bids.push_back(level(10'000 - i, i == 10 ? 45 : 10));
    asks.push_back(level(10'000 + i, 10));
  }
  REQUIRE(s.book.load_snapshot(snapshot(s.book.last_update_id(), bids, asks, 60)));
  s.detector.rebase(s.book);
  CHECK(s.detector.bucket_qty(Side::Bid, PriceTicks{9'990}) == QtyLots{10});  // runs behind
  CHECK(s.events().empty());
  CHECK(s.detector.bucket_qty(Side::Bid, PriceTicks{9'990}) == QtyLots{45});
  CHECK(s.detector.bucket_qty(Side::Bid, PriceTicks{9'910}) == QtyLots{0});
  CHECK(s.detector.stats().view_errors == 0);
}

TEST_CASE("similar size leaving one price and reaching another may be a migration",
          "[detector]") {
  Scenario s;
  s.set(Side::Bid, 9'990, 100);
  (void)s.events();
  SECTION("within the window and distance") {
    s.set(Side::Bid, 9'990, 10);
    s.wait(300);
    s.set(Side::Bid, 9'993, 90);
    const auto events = s.events(EventType::PossibleMigration);
    REQUIRE(events.size() == 1);
    CHECK(events[0].price == PriceTicks{9'990});
    CHECK(events[0].to_price == PriceTicks{9'993});
    CHECK(events[0].qty == QtyLots{80});
    CHECK(events[0].duration_us == 400'000);
    CHECK_THAT(events[0].score.value(), WithinAbs(1.0, 1e-12));
  }
  SECTION("the new size can appear first") {
    s.set(Side::Bid, 9'993, 100);
    s.set(Side::Bid, 9'990, 10);
    const auto events = s.events(EventType::PossibleMigration);
    REQUIRE(events.size() == 1);
    CHECK(events[0].price == PriceTicks{9'990});
    CHECK(events[0].duration_us == -100'000);
  }
  SECTION("one departure explains only one arrival") {
    s.set({{Side::Bid, 9'990, 10}, {Side::Bid, 9'993, 100}, {Side::Bid, 9'988, 100}});
    CHECK(s.events(EventType::PossibleMigration).size() == 1);
  }
  SECTION("one arrival explains only one departure") {
    s.set(Side::Bid, 9'988, 100);
    s.wait(1'500);
    (void)s.events();
    s.set(Side::Bid, 9'993, 100);
    s.set(Side::Bid, 9'990, 10);
    s.set(Side::Bid, 9'988, 10);
    CHECK(s.events(EventType::PossibleMigration).size() == 1);
  }
  SECTION("bids do not become asks") {
    s.set(Side::Bid, 9'999, 100);
    s.wait(1'500);
    (void)s.events();
    s.set({{Side::Bid, 9'999, 10}, {Side::Ask, 10'001, 100}});
    CHECK(s.events(EventType::PossibleMigration).empty());
  }
  SECTION("nothing is claimed before a baseline exists") {
    s.detector.reset(s.book);
    s.wait(300);
    (void)s.events();
    s.set({{Side::Bid, 9'990, 10}, {Side::Bid, 9'993, 100}});
    CHECK(s.events(EventType::PossibleMigration).empty());
  }
  SECTION("such matches happen all the time") {
    for (int i = 0; i < 12; ++i) {
      s.set(Side::Bid, 9'993, i % 2 == 0 ? 100 : 10);
      s.wait(100);
    }
    s.wait(1'000);
    (void)s.events();
    s.set({{Side::Bid, 9'990, 10}, {Side::Bid, 9'993, 100}});
    CHECK(s.events(EventType::PossibleMigration).empty());
  }
  SECTION("too late, too far, too different or the other side") {
    s.set(Side::Bid, 9'990, 10);
    s.set({{Side::Bid, 9'980, 100}, {Side::Bid, 9'992, 300}, {Side::Ask, 10'001, 100}});
    s.wait(1'100);
    s.set(Side::Bid, 9'993, 100);
    CHECK(s.events(EventType::PossibleMigration).empty());
  }
  SECTION("size that traded did not move") {
    s.trade(Side::Bid, 9'990, 90);
    s.set({{Side::Bid, 9'990, 10}, {Side::Bid, 9'993, 100}});
    CHECK(s.events(EventType::PossibleMigration).empty());
  }
}

namespace {
void flicker(Scenario& s, std::int64_t price, std::int64_t lifetime_ms, std::int64_t traded = 0) {
  s.set(Side::Ask, price, 90);
  s.wait(lifetime_ms - 100);
  if (traded > 0) s.trade(Side::Ask, price, traded);
  s.set(Side::Ask, price, 10);
  s.wait(1'500);
}
}  // namespace

TEST_CASE("repeated brief untraded size is a potential spoofing-like pattern", "[detector]") {
  Scenario s;
  flicker(s, 10'010, 1'000);
  flicker(s, 10'012, 1'000);
  CHECK(s.events(EventType::PotentialSpoofingLikePattern).empty());  // twice is not enough
  flicker(s, 10'010, 1'000);
  const auto events = s.events(EventType::PotentialSpoofingLikePattern);
  REQUIRE(events.size() == 1);
  CHECK(events[0].count == 3);
  CHECK(events[0].side == Side::Ask);
  CHECK(events[0].duration_us == 1'000'000);
  // Size 90/50-1 = 0.8, brevity 0.9, unexecuted 1. The zone, mid to 20 bps out,
  // is 0.4 of the band, so 1.2 of the 3 were to be expected: repetition 0.6.
  CHECK_THAT(events[0].score.value(), WithinAbs((0.8 + 0.9 + 1.0 + 0.6) / 4.0, 1e-12));
  flicker(s, 10'010, 1'000);
  CHECK(s.events(EventType::PotentialSpoofingLikePattern).empty());  // cooling down
  CHECK(to_string(events[0].type) == "POTENTIAL_SPOOFING_LIKE_PATTERN");
}

TEST_CASE("innocent explanations are not flagged as spoofing-like", "[detector]") {
  Scenario s;
  SECTION("it traded") {
    for (int i = 0; i < 5; ++i) flicker(s, 10'010, 1'000, 20);
  }
  SECTION("it built up gradually") {
    for (int i = 0; i < 5; ++i) {
      for (const std::int64_t qty : {30, 45, 60, 10}) s.set(Side::Ask, 10'010, qty);
      s.wait(500);
    }
  }
  SECTION("it stayed") {
    for (int i = 0; i < 5; ++i) flicker(s, 10'010, 11'000);
  }
  SECTION("the price moved and quotes followed") {
    for (int i = 0; i < 5; ++i) {
      s.set(Side::Ask, 10'010, 90);
      s.wait(500);
      s.mid += i % 2 == 0 ? 2.0 : -2.0;
      s.set(Side::Ask, 10'010, 10);
      s.wait(500);
    }
  }
  SECTION("it happens everywhere") {
    for (int round = 0; round < 3; ++round) {
      // Every fourth tick from 10002 to 10046, in an order that never clusters.
      for (std::int64_t i = 0; i < 12; ++i) flicker(s, 10'002 + i * 5 % 12 * 4, 300);
    }
  }
  SECTION("it happened in unrelated places") {
    for (const std::int64_t p : {10'003, 10'017, 10'031, 10'045}) flicker(s, p, 1'000);
  }
  CHECK(s.events(EventType::PotentialSpoofingLikePattern).empty());
}

TEST_CASE("a level that holds under heavy selling absorbs it", "[detector]") {
  Scenario s;
  s.set(Side::Bid, 9'999, 40);
  (void)s.events();
  SECTION("held") {
    for (int i = 0; i < 3; ++i) {
      s.trade(Side::Bid, 9'999, 15);
      s.set(Side::Bid, 9'999, 35);
    }
    const auto events = s.events(EventType::LiquidityAbsorption);
    REQUIRE(events.size() == 1);  // 45 traded against the 40 first displayed
    CHECK(events[0].qty == QtyLots{40});
    CHECK(events[0].executed == QtyLots{45});
    CHECK(events[0].remaining == QtyLots{35});
    CHECK_THAT(events[0].score.value(), WithinAbs(45.0 / 40.0 / 4.0, 1e-12));
  }
  SECTION("a minor part of the selling") {
    s.trade(Side::Bid, 9'950, 500);
    s.trade(Side::Bid, 9'999, 45);
    s.set(Side::Bid, 9'999, 35);
    for (const LiquidityEvent& e : s.events(EventType::LiquidityAbsorption)) {
      CHECK(e.price != PriceTicks{9'999});
    }
  }
  SECTION("gave way") {
    s.trade(Side::Bid, 9'999, 45);
    s.set(Side::Bid, 9'999, 20);
    CHECK(s.events(EventType::LiquidityAbsorption).empty());
  }
  SECTION("a trickle never adds up to an episode") {
    for (int i = 0; i < 15; ++i) {
      s.trade(Side::Bid, 9'999, 4);
      s.wait(4'000);
    }
    CHECK(s.events(EventType::LiquidityAbsorption).empty());
  }
  SECTION("too slow to be one episode") {
    for (int i = 0; i < 4; ++i) {
      s.trade(Side::Bid, 9'999, 15);
      s.wait(6'000);
    }
    CHECK(s.events(EventType::LiquidityAbsorption).empty());
  }
}

TEST_CASE("buckets combine neighbouring levels", "[detector]") {
  Scenario s{10};
  // Fills the 10-tick bucket 9990..9999 with small orders: no level is large.
  std::vector<Scenario::Change> all;
  for (std::int64_t p = 9'990; p < 10'000; ++p) all.push_back({Side::Bid, p, 45});
  s.set(all);
  const auto events = s.events(EventType::LiquidityAddition);
  REQUIRE(events.size() == 1);
  CHECK(events[0].price == PriceTicks{9'990});
  CHECK(events[0].qty == QtyLots{350});
  CHECK(events[0].bucket_ticks == 10);
}

TEST_CASE("nothing is reported while warming up", "[detector]") {
  DetectorConfig c = Scenario::config();
  c.warmup_s = 20;
  LiquidityDetector d{c, 1};
  OrderBook book;
  REQUIRE(book.load_snapshot(snapshot(1, {level(9'999, 10)}, {level(10'001, 10)})));
  d.reset(book);
  for (std::int64_t i = 1; i <= 100; ++i) {
    d.on_change({{Side::Bid, PriceTicks{9'990}, i % 2 == 1 ? 1'000 : -1'000}}, 10'000.0,
                i * 100'000, i * 100'000'000);
    d.advance(i * 100'000'000);
  }
  CHECK(d.take_events().empty());
  CHECK_FALSE(d.large_qty());
}

TEST_CASE("bad detector settings are refused", "[detector]") {
  DetectorConfig c;
  c.large_quantile = 0.5;  // below the significant quantile
  CHECK_THROWS_AS(LiquidityDetector(c, 1), std::invalid_argument);
  CHECK_THROWS_AS(LiquidityDetector(DetectorConfig{}, 0), std::invalid_argument);
}
