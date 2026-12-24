// Every expected number here was worked out by hand from the documented formula.
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <stdexcept>

#include "helpers.hpp"
#include "obl/metrics.hpp"

using namespace obl;
using namespace obl::test;
using Catch::Matchers::WithinRel;

namespace {

// Mid is 100 ticks, so one tick from mid is 100 bps.
OrderBook example() {
  OrderBook book;
  REQUIRE(book.load_snapshot(snapshot(1, {level(99, 30), level(98, 10), level(97, 20)},
                                      {level(101, 10), level(102, 20), level(103, 10)})));
  return book;
}

MetricsConfig config() {
  MetricsConfig c;
  c.imbalance_levels = {1, 2, 3, 4};
  c.depth_bands_bps = {50.0, 100.0, 250.0};
  c.weight_half_life_bps = 100.0;
  c.weight_band_bps = 250.0;
  return c;
}

}  // namespace

TEST_CASE("top of book metrics match worked values", "[metrics]") {
  const auto m = compute_metrics(example(), config());
  REQUIRE(m);
  CHECK(m->mid == 100.0);
  CHECK(m->spread == PriceTicks{2});
  CHECK_THAT(m->spread_bps, WithinRel(200.0));
  // (101*30 + 99*10) / 40: leans towards the ask because the bid is larger.
  CHECK_THAT(m->microprice, WithinRel(100.5));
  CHECK_THAT(m->microprice_minus_mid, WithinRel(0.5));
}

TEST_CASE("microprice survives very large prices", "[metrics]") {
  OrderBook book;
  REQUIRE(book.load_snapshot(
      snapshot(1, {level(900'000'000'000'000, 3)}, {level(900'000'000'000'001, 1)})));
  const auto m = compute_metrics(book, config());
  REQUIRE(m);
  CHECK(m->microprice_minus_mid == 0.25);
}

TEST_CASE("level imbalance matches worked values", "[metrics]") {
  const auto m = compute_metrics(example(), config());
  REQUIRE(m);
  REQUIRE(m->imbalance.size() == 4);
  CHECK_THAT(m->imbalance[0].value(), WithinRel(0.5));        // (30-10)/40
  CHECK_THAT(m->imbalance[1].value(), WithinRel(1.0 / 7.0));  // (40-30)/70
  CHECK_THAT(m->imbalance[2].value(), WithinRel(0.2));        // (60-40)/100
  CHECK_FALSE(m->imbalance[3]);                               // only three levels exist
}

TEST_CASE("depth bands accumulate outward from mid", "[metrics]") {
  const auto m = compute_metrics(example(), config());
  REQUIRE(m);
  REQUIRE(m->bands.size() == 3);
  CHECK(m->bands[0].bid == QtyLots{0});  // nothing within half a tick
  CHECK(m->bands[0].ask == QtyLots{0});
  CHECK_FALSE(m->bands[0].imbalance);
  CHECK(m->bands[1].bid == QtyLots{30});  // the band includes its edge
  CHECK(m->bands[1].ask == QtyLots{10});
  CHECK(m->bands[2].bid == QtyLots{40});
  CHECK(m->bands[2].ask == QtyLots{30});
  CHECK_THAT(m->bands[2].imbalance.value(), WithinRel(1.0 / 7.0));
}

TEST_CASE("weighted imbalance halves at each half-life", "[metrics]") {
  // Bid 30/2 + 10/4 = 17.5, ask 10/2 + 20/4 = 10; level three is out of band.
  const auto m = compute_metrics(example(), config());
  REQUIRE(m);
  CHECK_THAT(m->weighted_imbalance.value(), WithinRel(7.5 / 27.5));
}

TEST_CASE("values beyond the known depth are withheld", "[metrics]") {
  // The response was cut at three levels, so nothing past 97 and 103 is known.
  OrderBook book;
  REQUIRE(book.load_snapshot(snapshot(1, {level(99, 30), level(98, 10), level(97, 20)},
                                      {level(101, 10), level(102, 20), level(103, 10)}, 3)));
  MetricsConfig c = config();
  c.depth_bands_bps = {200.0, 500.0};
  c.weight_band_bps = 500.0;
  const auto m = compute_metrics(book, c);
  REQUIRE(m);
  CHECK(m->bands[0].complete);
  CHECK(m->bands[0].imbalance);
  CHECK_FALSE(m->bands[1].complete);
  CHECK_FALSE(m->bands[1].imbalance);
  CHECK(m->bands[1].bid == QtyLots{60});  // still a valid lower bound
  CHECK_FALSE(m->weighted_imbalance);
  CHECK_FALSE(concentration(book, Side::Bid, PriceTicks{1}, 500.0));
}

TEST_CASE("a one-sided book has no metrics", "[metrics]") {
  OrderBook book;
  REQUIRE(book.load_snapshot(snapshot(1, {level(99, 30)}, {})));
  CHECK_FALSE(compute_metrics(book, config()));
  CHECK_FALSE(concentration(book, Side::Bid, PriceTicks{1}, 50.0));
  CHECK_FALSE(imbalance(0.0, 0.0));
}

TEST_CASE("concentration matches worked values", "[metrics]") {
  const OrderBook book = example();
  const auto one = concentration(book, Side::Bid, PriceTicks{1}, 300.0);
  REQUIRE(one);
  CHECK(one->buckets == 3);
  CHECK_THAT(one->hhi, WithinRel(1400.0 / 3600.0));  // (30^2 + 10^2 + 20^2) / 60^2
  CHECK_THAT(one->top_share, WithinRel(0.5));
  CHECK(one->largest == level(99, 30));

  const auto two = concentration(book, Side::Bid, PriceTicks{2}, 300.0);
  REQUIRE(two);  // 99 and 98 share the bucket at 98; 97 is in the one at 96
  CHECK(two->buckets == 2);
  CHECK_THAT(two->hhi, WithinRel(2000.0 / 3600.0));
  CHECK(two->largest == level(98, 40));

  const auto asks = concentration(book, Side::Ask, PriceTicks{2}, 300.0);
  REQUIRE(asks);  // 101 and 102 round up to 102; 103 rounds up to 104
  CHECK(asks->largest == level(102, 30));
}

TEST_CASE("bad metric settings are refused", "[metrics]") {
  MetricsConfig c;
  c.weight_half_life_bps = 0.0;
  CHECK_THROWS_AS(validate(c), std::invalid_argument);
  c = {};
  c.imbalance_levels = {0};
  CHECK_THROWS_AS(validate(c), std::invalid_argument);
}
