#pragma once

#include <utility>
#include <vector>

#include "obl/events.hpp"

namespace obl::test {

inline Level level(std::int64_t price, std::int64_t qty) {
  return {PriceTicks{price}, QtyLots{qty}};
}

inline DepthDiff diff(UpdateId first, UpdateId last, std::vector<Level> bids = {},
                      std::vector<Level> asks = {}) {
  return {first, last, std::nullopt, std::move(bids), std::move(asks)};
}

inline DepthSnapshot snapshot(UpdateId id, std::vector<Level> bids, std::vector<Level> asks,
                              std::size_t limit = 5000) {
  return {id, limit, std::move(bids), std::move(asks)};
}

}  // namespace obl::test
