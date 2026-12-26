#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <vector>

#include "obl/events.hpp"
#include "obl/order_book.hpp"
#include "obl/types.hpp"

namespace obl {

struct HeatmapConfig {
  std::int64_t column_ms = 250;
  double bin_bps = 0.25;   ///< target bin height; rounded down to a round number of ticks
  double band_bps = 50.0;  ///< how far from mid each column reaches
};
void validate(const HeatmapConfig& config);

/// Rows of one side, lowest price first. Row i covers prices from
/// `(first_bin + i) * bin_ticks` up to the start of the next row.
struct HeatmapSide {
  std::int64_t first_bin{};
  std::vector<float> average;  ///< lots, time-weighted; NaN if not fully known
  std::vector<float> peak;     ///< lots, the most displayed at any moment
};

/// Displayed liquidity over [start, end). Times without a LIVE book are not
/// covered by any column, so an outage is a gap and never looks like emptiness.
struct HeatmapColumn {
  std::uint32_t index{};
  MonoNs start{};
  MonoNs end{};
  std::int64_t bin_ticks{};
  PriceTicks best_bid;  ///< at the end of the column
  PriceTicks best_ask;
  HeatmapSide bids;
  HeatmapSide asks;
};

/// Turns a stream of book changes into columns of a time-price heat map.
///
/// Between columns only the price bins that change are touched. Columns end on
/// multiples of `column_ms`, or early where the book is lost or replaced.
class HeatmapSampler {
 public:
  explicit HeatmapSampler(HeatmapConfig config);

  /// Finish every column that has ended by `now`. Call before changing the book.
  void advance(MonoNs now);
  /// Quantity changes that have just been applied to `book`.
  void on_change(const OrderBook& book, const std::vector<LevelDelta>& deltas, MonoNs now);
  /// `live` is null unless the book is LIVE. `replaced` means its contents changed
  /// other than through on_change().
  void on_state(const OrderBook* live, bool replaced, MonoNs now);

  [[nodiscard]] std::vector<HeatmapColumn> take_columns();
  [[nodiscard]] std::int64_t bin_ticks() const noexcept { return width_; }

 private:
  struct Cell {
    std::int64_t qty{};
    std::int64_t peak{};
    double area{};        ///< lots times nanoseconds since the column started
    MonoNs since{};       ///< area is complete up to here
  };
  using Cells = std::map<std::int64_t, Cell>;

  void rebuild(const OrderBook& book, MonoNs now);
  void close(MonoNs end);
  void note_touch(const OrderBook& book);
  void settle(Cell& cell, MonoNs until) const noexcept;
  [[nodiscard]] HeatmapSide extract(Cells& cells, Side side, std::int64_t low, std::int64_t high,
                                    MonoNs end) const;
  [[nodiscard]] std::int64_t bin_of(PriceTicks price) const noexcept { return price.v / width_; }

  HeatmapConfig config_;
  std::int64_t width_{};
  bool active_{};
  MonoNs start_{};
  MonoNs next_end_{};
  std::uint32_t next_index_{};
  Cells bids_;
  Cells asks_;
  KnownRange known_;
  PriceTicks best_bid_;
  PriceTicks best_ask_;
  std::vector<HeatmapColumn> done_;
};

}  // namespace obl
