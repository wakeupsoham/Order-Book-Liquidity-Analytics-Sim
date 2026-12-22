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

}  // namespace obl
