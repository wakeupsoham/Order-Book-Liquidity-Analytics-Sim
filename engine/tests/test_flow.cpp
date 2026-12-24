#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <cmath>
#include <random>
#include <vector>

#include "helpers.hpp"
#include "obl/flow.hpp"
#include "obl/rolling.hpp"

using namespace obl;
using namespace obl::test;
using Catch::Matchers::WithinAbs;
using Catch::Matchers::WithinRel;

namespace {
Trade trade(std::int64_t qty, bool buyer_is_maker) {
  return {PriceTicks{100}, QtyLots{qty}, 0, buyer_is_maker};
}
}  // namespace

TEST_CASE("buyer-maker trades are aggressive sells", "[flow]") {
  CHECK(trade(1, true).resting_side() == Side::Bid);
  TradeFlow flow{1'000};
  flow.push(0, trade(7, true), false);
  CHECK(flow.stats().sell_qty == 7);
  CHECK(flow.stats().buy_qty == 0);
}

TEST_CASE("trade flow matches worked values and expires", "[flow]") {
  TradeFlow flow{1'000};
  CHECK_FALSE(flow.stats().mean_qty);
  CHECK_FALSE(flow.stats().imbalance);
  flow.push(0, trade(10, false), false);
  flow.push(500, trade(30, false), true);
  flow.push(900, trade(20, true), false);
  TradeFlowStats s = flow.stats();
  CHECK(s.buy_qty == 40);
  CHECK(s.sell_qty == 20);
  CHECK(s.buy_count == 2);
  CHECK(s.sell_count == 1);
  CHECK(s.large_count == 1);
  CHECK(s.mean_qty.value() == 20.0);
  CHECK_THAT(s.imbalance.value(), WithinRel(1.0 / 3.0));
  flow.expire(999);
  CHECK(flow.stats().buy_qty == 40);
  flow.expire(1'000);  // exactly one window old has left
  CHECK(flow.stats().buy_qty == 30);
  flow.expire(5'000);
  s = flow.stats();
  CHECK(s.buy_qty + s.sell_qty == 0);
  CHECK(s.buy_count + s.sell_count + s.large_count == 0);
}

TEST_CASE("order flow imbalance contributions match worked values", "[flow]") {
  const Level bid = level(100, 50);
  const Level ask = level(101, 40);
  CHECK(ofi_contribution(bid, ask, bid, ask) == 0);
  CHECK(ofi_contribution(bid, ask, level(100, 65), ask) == 15);    // bid grew
  CHECK(ofi_contribution(bid, ask, level(100, 20), ask) == -30);   // bid shrank
  CHECK(ofi_contribution(bid, ask, bid, level(101, 55)) == -15);   // ask grew
  CHECK(ofi_contribution(bid, ask, bid, level(101, 10)) == 30);    // ask shrank
  CHECK(ofi_contribution(bid, level(102, 40), level(101, 5), level(102, 40)) == 5);  // bid rose
  CHECK(ofi_contribution(bid, ask, level(99, 80), ask) == -50);    // bid fell: old size gone
  CHECK(ofi_contribution(bid, ask, bid, level(102, 70)) == 40);    // ask rose: old size gone
  CHECK(ofi_contribution(level(99, 9), ask, level(99, 9), level(100, 6)) == -6);  // ask fell
}

TEST_CASE("order flow imbalance sums and normalizes over its window", "[flow]") {
  OrderFlowImbalance ofi{1'000};
  CHECK_FALSE(ofi.stats().normalized);
  ofi.push(0, 30, 100);
  ofi.push(600, -10, 60);
  CHECK(ofi.stats().ofi == 20);
  CHECK(ofi.stats().updates == 2);
  CHECK_THAT(ofi.stats().normalized.value(), WithinRel(0.5));  // 20 / (160 / 4)
  ofi.expire(1'200);
  CHECK(ofi.stats().ofi == -10);
}

TEST_CASE("rolling moments match a direct calculation", "[rolling]") {
  std::mt19937_64 rng{7};
  std::uniform_real_distribution<double> value{-1e4, 1e4};
  std::uniform_int_distribution<MonoNs> gap{0, 40};
  RollingMoments moments{1'000};
  std::vector<std::pair<MonoNs, double>> all;
  MonoNs now = 0;
  for (int i = 0; i < 20'000; ++i) {
    now += gap(rng);
    if (i % 5'000 == 4'999) now += 3'000;  // the window empties
    // Large outliers would expose lost precision after they leave.
    const double x = i % 97 == 0 ? value(rng) * 1e3 : value(rng);
    moments.push(now, x);
    all.emplace_back(now, x);
    if (i % 50 != 0) continue;
    std::vector<double> in;
    for (auto it = all.rbegin(); it != all.rend() && it->first > now - 1'000; ++it) {
      in.push_back(it->second);
    }
    double mean = 0.0;
    for (const double v : in) mean += v / static_cast<double>(in.size());
    double m2 = 0.0;
    for (const double v : in) m2 += (v - mean) * (v - mean);
    REQUIRE(moments.count() == in.size());
    REQUIRE_THAT(moments.mean().value(), WithinAbs(mean, 1e-6));
    if (in.size() < 2) {
      REQUIRE_FALSE(moments.stddev());
    } else {
      const double sd = std::sqrt(m2 / static_cast<double>(in.size() - 1));
      REQUIRE_THAT(moments.stddev().value(), WithinRel(sd, 1e-6));
    }
  }
}

TEST_CASE("rolling moments of a constant have no spread", "[rolling]") {
  RollingMoments moments{100};
  CHECK_FALSE(moments.mean());
  for (MonoNs t = 0; t < 1'000; ++t) moments.push(t, 0.1);
  CHECK(moments.count() == 100);
  CHECK_THAT(moments.mean().value(), WithinRel(0.1));
  CHECK_THAT(moments.stddev().value(), WithinAbs(0.0, 1e-9));
}

TEST_CASE("quantile bins cover every value within 6.25%", "[rolling]") {
  std::size_t last = 0;
  for (std::int64_t v = 0; v < 100'000; ++v) {
    const std::size_t bin = RollingQuantile::bin_of(v);
    REQUIRE((bin == last || bin == last + 1));
    last = bin;
    const std::int64_t edge = RollingQuantile::upper_edge(bin);
    REQUIRE(edge >= v);
    REQUIRE(static_cast<double>(edge) <= static_cast<double>(v) * 1.0625);
  }
  constexpr auto kMax = std::numeric_limits<std::int64_t>::max();
  CHECK(RollingQuantile::upper_edge(RollingQuantile::bin_of(kMax)) == kMax);
  CHECK(RollingQuantile::bin_of(kMax) == 60 * 16 - 1);
}

TEST_CASE("rolling quantiles match sorting and forget old batches", "[rolling]") {
  std::mt19937_64 rng{11};
  std::lognormal_distribution<double> size{8.0, 2.0};
  RollingQuantile quantiles{20};
  CHECK_FALSE(quantiles.quantile(0.5));
  std::vector<std::vector<std::int64_t>> batches;
  for (int i = 0; i < 100; ++i) {
    std::vector<std::int64_t> batch;
    for (int k = 0; k < 50; ++k) batch.push_back(static_cast<std::int64_t>(size(rng)) + 1);
    quantiles.push(batch);
    batches.push_back(batch);
    std::vector<std::int64_t> kept;
    for (std::size_t b = batches.size() > 20 ? batches.size() - 20 : 0; b < batches.size(); ++b) {
      kept.insert(kept.end(), batches[b].begin(), batches[b].end());
    }
    std::ranges::sort(kept);
    for (const double q : {0.0, 0.5, 0.95, 0.99, 1.0}) {
      const auto rank = std::max<std::size_t>(
          1, static_cast<std::size_t>(std::ceil(q * static_cast<double>(kept.size()))));
      const std::int64_t exact = kept[rank - 1];
      const std::int64_t got = quantiles.quantile(q).value();
      REQUIRE(got >= exact);
      REQUIRE(static_cast<double>(got) <= static_cast<double>(exact) * 1.0625);
    }
  }
}
