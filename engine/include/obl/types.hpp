#pragma once

#include <compare>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace obl {

/// Price as an integer count of 10^-price_decimals. Exact: never a float.
struct PriceTicks {
  std::int64_t v{};
  friend constexpr auto operator<=>(const PriceTicks&, const PriceTicks&) = default;
};

/// Quantity as an integer count of 10^-qty_decimals. Exact: never a float.
struct QtyLots {
  std::int64_t v{};
  friend constexpr auto operator<=>(const QtyLots&, const QtyLots&) = default;
};

using UpdateId = std::uint64_t;
/// Local monotonic clock, nanoseconds. Only ever supplied by the caller.
using MonoNs = std::int64_t;

enum class Side : std::uint8_t { Bid, Ask };

/// One aggregated price level. This is the total displayed quantity at a price,
/// NOT an individual order: public depth feeds carry no order identities.
struct Level {
  PriceTicks price;
  QtyLots qty;
  friend constexpr bool operator==(const Level&, const Level&) = default;
};

// Hard limits on untrusted input. Together they prove that summing a whole
// side of the book cannot overflow int64.
inline constexpr std::int64_t kMaxPriceTicks = 1'000'000'000'000'000;
inline constexpr std::int64_t kMaxQtyLots = 40'000'000'000'000;
inline constexpr std::size_t kMaxLevelsPerSide = 200'000;
static_assert(kMaxQtyLots <= std::numeric_limits<std::int64_t>::max() /
                                 static_cast<std::int64_t>(kMaxLevelsPerSide));

}  // namespace obl
