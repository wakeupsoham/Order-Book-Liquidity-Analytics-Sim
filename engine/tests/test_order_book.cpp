#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "helpers.hpp"
#include "obl/order_book.hpp"

using namespace obl;
using namespace obl::test;
using Catch::Approx;

namespace {
OrderBook sample_book() {
  OrderBook book;
  REQUIRE(book.load_snapshot(snapshot(100, {level(99, 10), level(98, 20), level(95, 5)},
                                      {level(101, 7), level(103, 9), level(110, 1)})));
  return book;
}
}  // namespace

TEST_CASE("a new book is invalid and empty", "[book]") {
  OrderBook book;
  CHECK_FALSE(book.valid());
  CHECK_FALSE(book.best_bid());
  CHECK_FALSE(book.mid_ticks());
  CHECK(book.apply(diff(1, 1)).error() == BookError::NotInitialized);
}

TEST_CASE("snapshot loading sets every derived value", "[book]") {
  const OrderBook book = sample_book();
  CHECK(book.valid());
  CHECK(book.last_update_id() == 100);
  CHECK(book.best_bid() == level(99, 10));
  CHECK(book.best_ask() == level(101, 7));
  CHECK(book.mid_ticks() == 100.0);
  CHECK(book.spread() == PriceTicks{2});
  CHECK(*book.spread_bps() == Approx(200.0));
}

TEST_CASE("mid keeps the half tick", "[book]") {
  OrderBook book;
  REQUIRE(book.load_snapshot(snapshot(1, {level(4'537'755, 1)}, {level(4'537'756, 1)})));
  CHECK(book.mid_ticks() == 4'537'755.5);
  CHECK(*book.spread_bps() == Approx(0.0022037).epsilon(1e-4));
}

TEST_CASE("updates add, replace and remove levels", "[book]") {
  OrderBook book = sample_book();

  REQUIRE(book.apply(diff(101, 101, {level(97, 3)})).value() == ApplyOutcome::Applied);
  CHECK(book.quantity_at(Side::Bid, PriceTicks{97}) == QtyLots{3});

  // Quantities are absolute: 10 becomes 4, not 14.
  REQUIRE(book.apply(diff(102, 102, {level(99, 4)})).ok());
  CHECK(book.best_bid() == level(99, 4));

  REQUIRE(book.apply(diff(103, 103, {level(99, 0)}, {level(101, 0)})).ok());
  CHECK(book.best_bid() == level(98, 20));
  CHECK(book.best_ask() == level(103, 9));
  CHECK(book.quantity_at(Side::Bid, PriceTicks{99}) == QtyLots{0});

  REQUIRE(book.apply(diff(104, 104, {level(50, 0)})).ok());  // unknown level: harmless
  CHECK(book.level_count(Side::Bid) == 3);
  CHECK(book.last_update_id() == 104);
}

TEST_CASE("the last entry wins when a price repeats in one event", "[book]") {
  OrderBook book = sample_book();
  REQUIRE(book.apply(diff(101, 101, {level(97, 3), level(97, 8)})).ok());
  CHECK(book.quantity_at(Side::Bid, PriceTicks{97}) == QtyLots{8});
}

TEST_CASE("update ID continuity", "[book][sequence]") {
  OrderBook book = sample_book();  // L = 100

  SECTION("events already covered are ignored") {
    const auto before = book.digest();
    CHECK(book.apply(diff(90, 100, {level(99, 1)})).value() == ApplyOutcome::IgnoredOld);
    CHECK(book.digest() == before);
  }
  SECTION("U = L + 1 is contiguous") {
    CHECK(book.apply(diff(101, 105)).value() == ApplyOutcome::Applied);
    CHECK(book.last_update_id() == 105);
  }
  SECTION("an event straddling L is applied") {
    CHECK(book.apply(diff(95, 101, {level(99, 1)})).value() == ApplyOutcome::Applied);
    CHECK(book.best_bid() == level(99, 1));
  }
  SECTION("U = L + 2 is a gap and destroys the book") {
    CHECK(book.apply(diff(102, 105)).error() == BookError::SequenceGap);
    CHECK_FALSE(book.valid());
    CHECK_FALSE(book.best_bid());
    CHECK(book.last_error() == BookError::SequenceGap);
    // Even a contiguous event cannot revive it, and the cause is kept.
    CHECK(book.apply(diff(101, 101)).error() == BookError::NotInitialized);
    CHECK(book.last_error() == BookError::SequenceGap);
  }
  SECTION("an inverted ID range is malformed") {
    CHECK(book.apply(diff(105, 101)).error() == BookError::MalformedIdRange);
  }
}

TEST_CASE("bad values invalidate the book", "[book][invariants]") {
  const auto apply_error = [](DepthDiff d) {
    OrderBook book = sample_book();
    const auto result = book.apply(d);
    CHECK_FALSE(book.valid());
    CHECK(book.level_count(Side::Bid) == 0);
    return result.error();
  };
  CHECK(apply_error(diff(101, 101, {level(99, -1)})) == BookError::NegativeQuantity);
  CHECK(apply_error(diff(101, 101, {}, {level(0, 1)})) == BookError::PriceOutOfRange);
  CHECK(apply_error(diff(101, 101, {level(-5, 1)})) == BookError::PriceOutOfRange);
  CHECK(apply_error(diff(101, 101, {level(kMaxPriceTicks + 1, 0)})) == BookError::PriceOutOfRange);
  CHECK(apply_error(diff(101, 101, {level(9, kMaxQtyLots + 1)})) == BookError::QuantityTooLarge);
}

TEST_CASE("locked and crossed books are invalid", "[book][invariants]") {
  OrderBook book = sample_book();
  SECTION("locked") {
    CHECK(book.apply(diff(101, 101, {level(101, 1)})).error() == BookError::LockedOrCrossed);
  }
  SECTION("crossed") {
    CHECK(book.apply(diff(101, 101, {level(102, 1)})).error() == BookError::LockedOrCrossed);
  }
  SECTION("moving both sides in one event is not a cross") {
    CHECK(book.apply(diff(101, 101, {level(102, 1)}, {level(101, 0)})).ok());
    CHECK(book.best_bid() == level(102, 1));
  }
  SECTION("in a snapshot") {
    CHECK(book.load_snapshot(snapshot(1, {level(10, 1)}, {level(10, 1)})).error() ==
          BookError::LockedOrCrossed);
    CHECK_FALSE(book.valid());
  }
}

TEST_CASE("bad snapshots are refused", "[book][invariants]") {
  OrderBook book;
  CHECK(book.load_snapshot(snapshot(1, {level(9, 0)}, {})).error() ==
        BookError::ZeroQuantityInSnapshot);
  CHECK(book.load_snapshot(snapshot(1, {level(9, 1), level(9, 2)}, {})).error() ==
        BookError::DuplicateSnapshotLevel);
  std::vector<Level> many;
  for (std::size_t i = 0; i <= kMaxLevelsPerSide; ++i) {
    many.push_back(level(static_cast<std::int64_t>(i) + 1, 1));
  }
  CHECK(book.load_snapshot(snapshot(1, {}, many)).error() == BookError::TooManyLevels);
}

TEST_CASE("updates cannot grow the book without bound", "[book][invariants]") {
  OrderBook book;
  std::vector<Level> asks;
  for (std::size_t i = 0; i < kMaxLevelsPerSide; ++i) {
    asks.push_back(level(static_cast<std::int64_t>(i) + 10, kMaxQtyLots));
  }
  REQUIRE(book.load_snapshot(snapshot(1, {}, asks, kMaxLevelsPerSide + 1)));
  // The largest permitted book still sums without overflow.
  CHECK(book.depth_to_price(Side::Ask, PriceTicks{kMaxPriceTicks}).qty.v ==
        kMaxQtyLots * static_cast<std::int64_t>(kMaxLevelsPerSide));
  CHECK(book.apply(diff(2, 2, {}, {level(9, 1)})).error() == BookError::TooManyLevels);
}

TEST_CASE("an empty side leaves derived values undefined, not zero", "[book]") {
  OrderBook book;
  REQUIRE(book.load_snapshot(snapshot(1, {level(9, 1)}, {})));
  CHECK(book.valid());
  CHECK(book.best_bid() == level(9, 1));
  CHECK_FALSE(book.best_ask());
  CHECK_FALSE(book.mid_ticks());
  CHECK_FALSE(book.spread());
  CHECK_FALSE(book.spread_bps());
  CHECK_FALSE(book.coverage_bps());
}

TEST_CASE("top-N ordering", "[book]") {
  const OrderBook book = sample_book();
  CHECK(book.top(Side::Bid, 2) == std::vector{level(99, 10), level(98, 20)});
  CHECK(book.top(Side::Ask, 2) == std::vector{level(101, 7), level(103, 9)});
  CHECK(book.top(Side::Ask, 50).size() == 3);
  CHECK(book.top(Side::Bid, 0).empty());
}

TEST_CASE("bucketing rounds away from the spread", "[book]") {
  const OrderBook book = sample_book();
  CHECK(book.aggregate(Side::Bid, PriceTicks{10}, 5) == std::vector{level(90, 35)});
  CHECK(book.aggregate(Side::Ask, PriceTicks{10}, 5) == std::vector{level(110, 17)});
  CHECK(book.aggregate(Side::Ask, PriceTicks{5}, 1) == std::vector{level(105, 16)});
  CHECK(book.aggregate(Side::Bid, PriceTicks{1}, 9) == book.top(Side::Bid, 9));
  CHECK_THROWS_AS(book.aggregate(Side::Bid, PriceTicks{0}, 5), std::invalid_argument);
}

TEST_CASE("cumulative depth is inclusive and reports completeness", "[book]") {
  OrderBook book;
  // limit 3 is filled by both sides, so both are assumed cut off.
  REQUIRE(book.load_snapshot(snapshot(1, {level(99, 10), level(98, 20), level(95, 5)},
                                      {level(101, 7), level(103, 9), level(110, 1)}, 3)));
  const auto near = book.depth_to_price(Side::Bid, PriceTicks{98});
  CHECK(near.qty == QtyLots{30});
  CHECK(near.levels == 2);
  CHECK(near.complete);
  CHECK(book.depth_to_price(Side::Ask, PriceTicks{102}).qty == QtyLots{7});
  CHECK(book.depth_to_price(Side::Ask, PriceTicks{100}).qty == QtyLots{0});
  CHECK_FALSE(book.depth_to_price(Side::Bid, PriceTicks{94}).complete);
  CHECK_FALSE(book.depth_to_price(Side::Ask, PriceTicks{111}).complete);
  CHECK(*book.coverage_bps() == Approx(500.0));  // 100 -> 95 is the nearer edge
}

TEST_CASE("a side shorter than the limit is fully known", "[book]") {
  const OrderBook book = sample_book();
  CHECK(book.known_range() == KnownRange{});
  CHECK(book.depth_to_price(Side::Bid, PriceTicks{1}).complete);
  CHECK_FALSE(book.coverage_bps());
}

TEST_CASE("comparison only covers prices both books know", "[book][audit]") {
  OrderBook a;
  OrderBook b;
  REQUIRE(a.load_snapshot(snapshot(5, {level(99, 1), level(98, 1)}, {level(101, 1)}, 2)));
  REQUIRE(b.load_snapshot(snapshot(5, {level(99, 1)}, {level(101, 1)}, 1)));
  auto result = OrderBook::compare(a, b);  // 98 is outside b's range
  CHECK(result.compared == 2);
  CHECK(result.mismatched == 0);

  REQUIRE(b.apply(diff(6, 6, {level(99, 2)})).ok());
  CHECK(OrderBook::compare(a, b).mismatched == 1);
  REQUIRE(b.apply(diff(7, 7, {level(99, 0)}, {level(100, 4)})).ok());
  result = OrderBook::compare(a, b);
  CHECK(result.compared == 3);
  CHECK(result.mismatched == 2);
}

TEST_CASE("digest reflects contents, not history", "[book]") {
  OrderBook a = sample_book();
  OrderBook b = sample_book();
  REQUIRE(a.apply(diff(101, 102, {level(97, 1)})).ok());
  REQUIRE(b.apply(diff(101, 101, {level(97, 9)})).ok());
  CHECK(a.digest() != b.digest());
  REQUIRE(b.apply(diff(102, 102, {level(97, 1)})).ok());
  CHECK(a.digest() == b.digest());
}
