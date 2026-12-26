#pragma once

// Metrics that depend only on the current book. Formulas, units and edge cases
// are documented in docs/ANALYTICS_METHODOLOGY.md. An undefined value is always
// empty, never zero.

#include <cstddef>
#include <optional>
#include <vector>

#include "obl/order_book.hpp"
#include "obl/types.hpp"

namespace obl {

struct MetricsConfig {
  std::vector<std::size_t> imbalance_levels{5, 10, 20};
  std::vector<double> depth_bands_bps{5.0, 10.0, 25.0, 50.0};
  double weight_half_life_bps = 5.0;  ///< distance at which a level's weight halves
  double weight_band_bps = 50.0;      ///< levels further out are ignored
};

/// Displayed liquidity within a distance of mid. Quantities are lower bounds
/// when `complete` is false, and no imbalance is given.
struct BandDepth {
  double bps{};
  QtyLots bid;
  QtyLots ask;
  bool complete{};
  std::optional<double> imbalance;
};

/// How unevenly liquidity is spread over price buckets.
struct Concentration {
  double hhi{};        ///< sum of squared shares: 1/n if even over n, 1 if in one
  double top_share{};  ///< share held by the largest bucket
  Level largest;       ///< that bucket
  std::size_t buckets{};
};

struct BookMetrics {
  double mid{};          ///< ticks
  PriceTicks spread;     ///< ticks
  double spread_bps{};
  double microprice{};   ///< ticks
  double microprice_minus_mid{};
  std::vector<std::optional<double>> imbalance;  ///< one per configured level count
  std::vector<BandDepth> bands;
  std::optional<double> weighted_imbalance;
};

/// (bid - ask) / (bid + ask), in [-1, 1]. Empty if both are zero.
[[nodiscard]] std::optional<double> imbalance(double bid, double ask) noexcept;

/// Imbalance of the best `n` levels. Empty if either side has fewer, because the
/// two sums would then not be comparable.
[[nodiscard]] std::optional<double> level_imbalance(const OrderBook& book, std::size_t n);

/// Empty unless the book has both a bid and an ask.
[[nodiscard]] std::optional<BookMetrics> compute_metrics(const OrderBook& book,
                                                         const MetricsConfig& config);

/// Over buckets of `width` ticks within `band_bps` of mid. Empty if that side
/// has nothing in the band, or if the band is not fully known.
[[nodiscard]] std::optional<Concentration> concentration(const OrderBook& book, Side side,
                                                         PriceTicks width, double band_bps);

/// Start of a price's bucket. Bids round down and asks round up, away from the
/// spread, as in OrderBook::aggregate().
[[nodiscard]] constexpr PriceTicks bucket_of(Side side, PriceTicks price,
                                             std::int64_t width) noexcept {
  return side == Side::Bid ? PriceTicks{price.v / width * width}
                           : PriceTicks{(price.v + width - 1) / width * width};
}

/// Furthest whole tick from mid that is still within `bps`.
[[nodiscard]] PriceTicks band_limit(Side side, double mid, double bps) noexcept;

/// 1, 2 or 5 times a power of ten: the largest that is not above `x`, or 1.
[[nodiscard]] std::int64_t round_step(double x) noexcept;

void validate(const MetricsConfig& config);

}  // namespace obl
