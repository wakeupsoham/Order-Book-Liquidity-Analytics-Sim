// Random update streams checked against a reference model that is deliberately
// naive: an unsorted list searched linearly, sharing no code with OrderBook.
#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <random>
#include <vector>

#include "helpers.hpp"
#include "obl/order_book.hpp"

using namespace obl;
using namespace obl::test;

namespace {

struct NaiveSide {
  std::vector<Level> levels;

  void set(Level update) {
    std::erase_if(levels, [&](const Level& l) { return l.price == update.price; });
    if (update.qty.v != 0) levels.push_back(update);
  }
  [[nodiscard]] std::vector<Level> sorted(bool descending) const {
    auto out = levels;
    std::sort(out.begin(), out.end(), [descending](const Level& a, const Level& b) {
      return descending ? a.price > b.price : a.price < b.price;
    });
    return out;
  }
};

}  // namespace

TEST_CASE("the book matches a naive model under random updates", "[book][property]") {
  for (std::uint64_t seed = 1; seed <= 20; ++seed) {
    std::mt19937_64 rng(seed);
    const auto pick = [&rng](std::int64_t lo, std::int64_t hi) {
      return std::uniform_int_distribution<std::int64_t>(lo, hi)(rng);
    };
    OrderBook book;
    REQUIRE(book.load_snapshot(snapshot(0, {}, {})));
    NaiveSide bids;
    NaiveSide asks;
    UpdateId id = 0;
    std::int64_t centre = 1000;

    for (int step = 0; step < 1500; ++step) {
      centre = std::clamp<std::int64_t>(centre + pick(-2, 2), 200, 1800);
      DepthDiff d = diff(id + 1, id + static_cast<UpdateId>(pick(1, 5)));
      id = d.last_id;
      // Clear anything the moving centre would cross, as an exchange would.
      for (const Level& l : bids.levels) {
        if (l.price.v >= centre) d.bids.push_back({l.price, QtyLots{0}});
      }
      for (const Level& l : asks.levels) {
        if (l.price.v <= centre) d.asks.push_back({l.price, QtyLots{0}});
      }
      for (auto n = pick(0, 8); n > 0; --n) {
        const auto qty = pick(0, 3) == 0 ? 0 : pick(1, 1000);
        if (pick(0, 1) == 0) {
          d.bids.push_back(level(centre - pick(1, 60), qty));
        } else {
          d.asks.push_back(level(centre + pick(1, 60), qty));
        }
      }
      for (const Level& l : d.bids) bids.set(l);
      for (const Level& l : d.asks) asks.set(l);

      const auto outcome = book.apply(d);
      INFO("seed " << seed << " step " << step);
      REQUIRE(outcome.ok());
      const auto want_bids = bids.sorted(true);
      const auto want_asks = asks.sorted(false);
      REQUIRE(book.top(Side::Bid, 100'000) == want_bids);
      REQUIRE(book.top(Side::Ask, 100'000) == want_asks);

      const PriceTicks limit{centre - pick(0, 60)};
      std::int64_t sum = 0;
      for (const Level& l : want_bids) sum += l.price >= limit ? l.qty.v : 0;
      REQUIRE(book.depth_to_price(Side::Bid, limit).qty.v == sum);

      const PriceTicks width{pick(1, 25)};
      std::int64_t total = 0;
      std::int64_t bucketed = 0;
      for (const Level& l : want_asks) total += l.qty.v;
      for (const Level& l : book.aggregate(Side::Ask, width, 100'000)) bucketed += l.qty.v;
      REQUIRE(bucketed == total);
    }
  }
}
