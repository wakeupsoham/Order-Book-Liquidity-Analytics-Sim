#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include "obl/types.hpp"

namespace obl {

/// Incremental update covering exchange update IDs [first_id, last_id].
/// Quantities are absolute replacements, not deltas; zero removes the level.
struct DepthDiff {
  UpdateId first_id{};
  UpdateId last_id{};
  std::optional<std::int64_t> exchange_ts_us;
  std::vector<Level> bids;
  std::vector<Level> asks;
};

/// REST snapshot. `limit` is the per-side level count that was requested; a
/// side that fills it is assumed to be cut off there.
struct DepthSnapshot {
  UpdateId last_update_id{};
  std::size_t limit{};
  std::vector<Level> bids;
  std::vector<Level> asks;
};

/// Change in displayed quantity at one price, in one depth event.
struct LevelDelta {
  Side side;
  PriceTicks price;
  std::int64_t delta;
};

/// Aggregate trade: one taker order's fills at a single price.
struct Trade {
  PriceTicks price;
  QtyLots qty;
  std::int64_t trade_ts_us{};
  /// True if the buyer's order was resting, so the aggressor sold.
  bool buyer_is_maker{};

  /// The side of the book the trade took liquidity from.
  [[nodiscard]] Side resting_side() const noexcept {
    return buyer_is_maker ? Side::Bid : Side::Ask;
  }
};

/// Best bid and ask after one book update. A side with no quote is empty.
struct Quote {
  std::optional<Level> bid;
  std::optional<Level> ask;
};

}  // namespace obl
