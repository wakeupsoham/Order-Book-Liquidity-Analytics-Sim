#include "obl/metrics.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace obl {
namespace {

template <class Book>
double weighted_quantity(const Book& book, double mid, const MetricsConfig& config) {
  double total = 0.0;
  for (const auto& [price, qty] : book) {
    const double distance_bps = std::abs(static_cast<double>(price.v) - mid) / mid * 1e4;
    if (distance_bps > config.weight_band_bps) break;
    total += static_cast<double>(qty.v) * std::exp2(-distance_bps / config.weight_half_life_bps);
  }
  return total;
}

double top_quantity(const auto& book, std::size_t n) {
  std::int64_t total = 0;
  for (auto it = book.begin(); it != book.end() && n > 0; ++it, --n) total += it->second.v;
  return static_cast<double>(total);
}

template <class Book>
std::optional<Concentration> concentrate(const Book& book, Side side, std::int64_t width,
                                         PriceTicks limit) {
  Concentration out;
  const auto beyond = book.key_comp();
  double total = 0.0;
  double squares = 0.0;
  Level bucket{PriceTicks{0}, QtyLots{0}};
  const auto close_bucket = [&] {
    if (bucket.qty.v == 0) return;
    const auto q = static_cast<double>(bucket.qty.v);
    total += q;
    squares += q * q;
    ++out.buckets;
    if (bucket.qty > out.largest.qty) out.largest = bucket;
  };
  for (const auto& [price, qty] : book) {
    if (beyond(limit, price)) break;
    const PriceTicks start = bucket_of(side, price, width);
    if (start != bucket.price) {
      close_bucket();
      bucket = {start, QtyLots{0}};
    }
    bucket.qty.v += qty.v;
  }
  close_bucket();
  if (out.buckets == 0) return std::nullopt;
  out.hhi = squares / (total * total);
  out.top_share = static_cast<double>(out.largest.qty.v) / total;
  return out;
}

}  // namespace

std::optional<double> imbalance(double bid, double ask) noexcept {
  const double total = bid + ask;
  if (!(total > 0.0)) return std::nullopt;
  return (bid - ask) / total;
}

std::optional<double> level_imbalance(const OrderBook& book, std::size_t n) {
  if (book.level_count(Side::Bid) < n || book.level_count(Side::Ask) < n) return std::nullopt;
  return imbalance(top_quantity(book.bids(), n), top_quantity(book.asks(), n));
}

PriceTicks band_limit(Side side, double mid, double bps) noexcept {
  const double offset = mid * bps / 1e4;
  return side == Side::Bid ? PriceTicks{static_cast<std::int64_t>(std::ceil(mid - offset))}
                           : PriceTicks{static_cast<std::int64_t>(std::floor(mid + offset))};
}

std::optional<BookMetrics> compute_metrics(const OrderBook& book, const MetricsConfig& config) {
  const auto bid = book.best_bid();
  const auto ask = book.best_ask();
  if (!bid || !ask) return std::nullopt;

  BookMetrics m;
  m.mid = *book.mid_ticks();
  m.spread = *book.spread();
  m.spread_bps = *book.spread_bps();

  // (Pa*Qb + Pb*Qa) / (Qb + Qa), written relative to mid. The direct form
  // subtracts large nearly equal numbers. Book levels are never zero-sized.
  const auto qb = static_cast<double>(bid->qty.v);
  const auto qa = static_cast<double>(ask->qty.v);
  m.microprice_minus_mid = static_cast<double>(m.spread.v) / 2.0 * ((qb - qa) / (qb + qa));
  m.microprice = m.mid + m.microprice_minus_mid;

  for (const std::size_t n : config.imbalance_levels) {
    m.imbalance.push_back(level_imbalance(book, n));
  }

  for (const double bps : config.depth_bands_bps) {
    const DepthSum b = book.depth_to_price(Side::Bid, band_limit(Side::Bid, m.mid, bps));
    const DepthSum a = book.depth_to_price(Side::Ask, band_limit(Side::Ask, m.mid, bps));
    BandDepth band{bps, b.qty, a.qty, b.complete && a.complete, std::nullopt};
    if (band.complete) {
      band.imbalance = imbalance(static_cast<double>(b.qty.v), static_cast<double>(a.qty.v));
    }
    m.bands.push_back(band);
  }

  const KnownRange& known = book.known_range();
  if (known.contains(band_limit(Side::Bid, m.mid, config.weight_band_bps)) &&
      known.contains(band_limit(Side::Ask, m.mid, config.weight_band_bps))) {
    m.weighted_imbalance = imbalance(weighted_quantity(book.bids(), m.mid, config),
                                     weighted_quantity(book.asks(), m.mid, config));
  }
  return m;
}

std::optional<Concentration> concentration(const OrderBook& book, Side side, PriceTicks width,
                                           double band_bps) {
  if (width.v <= 0) throw std::invalid_argument("concentration: width must be positive");
  const auto mid = book.mid_ticks();
  if (!mid) return std::nullopt;
  const PriceTicks limit = band_limit(side, *mid, band_bps);
  if (!book.known_range().contains(limit)) return std::nullopt;
  return side == Side::Bid ? concentrate(book.bids(), side, width.v, limit)
                           : concentrate(book.asks(), side, width.v, limit);
}

std::int64_t round_step(double x) noexcept {
  std::int64_t best = 1;
  for (std::int64_t power = 1; power <= kMaxPriceTicks / 10; power *= 10) {
    for (const std::int64_t m : {1, 2, 5}) {
      if (static_cast<double>(m * power) <= x) best = m * power;
    }
  }
  return best;
}

void validate(const MetricsConfig& config) {
  const auto positive = [](double x) { return std::isfinite(x) && x > 0.0; };
  if (config.imbalance_levels.empty() ||
      std::ranges::any_of(config.imbalance_levels, [](std::size_t n) { return n == 0; }) ||
      !std::ranges::all_of(config.depth_bands_bps, positive) ||
      !positive(config.weight_half_life_bps) || !positive(config.weight_band_bps)) {
    throw std::invalid_argument("MetricsConfig: values must be positive");
  }
}

}  // namespace obl
