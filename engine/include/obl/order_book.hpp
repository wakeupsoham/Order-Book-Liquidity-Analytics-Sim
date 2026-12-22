#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string_view>
#include <vector>

#include "obl/events.hpp"
#include "obl/result.hpp"
#include "obl/types.hpp"

namespace obl {

enum class BookError : std::uint8_t {
  NotInitialized,
  MalformedIdRange,
  PriceOutOfRange,
  NegativeQuantity,
  QuantityTooLarge,
  ZeroQuantityInSnapshot,
  DuplicateSnapshotLevel,
  TooManyLevels,
  SequenceGap,
  LockedOrCrossed,
};
[[nodiscard]] std::string_view to_string(BookError error) noexcept;

enum class ApplyOutcome : std::uint8_t { Applied, IgnoredOld };

/// Closed price interval in which every resting level is known. An empty bound
/// means the snapshot reached the end of that side, so nothing is hidden there.
struct KnownRange {
  std::optional<PriceTicks> floor;
  std::optional<PriceTicks> ceiling;

  [[nodiscard]] bool contains(PriceTicks price) const noexcept;
  [[nodiscard]] KnownRange intersect(const KnownRange& other) const noexcept;
  friend bool operator==(const KnownRange&, const KnownRange&) = default;
};

struct DepthSum {
  QtyLots qty;
  std::size_t levels{};
  bool complete{};  ///< false if the range extends past what the book knows
};

struct BookComparison {
  std::size_t compared{};
  std::size_t mismatched{};
};

/// Aggregated limit order book for one symbol.
///
/// Fail-closed: any error while loading or applying clears the book and marks
/// it invalid, so a damaged book can never be read as if it were good. The only
/// way back to valid is a new snapshot. Not thread-safe; it has one owner.
class OrderBook {
 public:
  using Bids = std::map<PriceTicks, QtyLots, std::greater<>>;
  using Asks = std::map<PriceTicks, QtyLots, std::less<>>;

  Result<void, BookError> load_snapshot(const DepthSnapshot& snapshot);

  /// Applies an event if it is contiguous. Events already covered by the book
  /// are ignored. If a price repeats within one event, the last entry wins.
  Result<ApplyOutcome, BookError> apply(const DepthDiff& diff);

  void reset() noexcept;

  [[nodiscard]] bool valid() const noexcept { return valid_; }
  /// Why the book is invalid; empty while valid or after reset().
  [[nodiscard]] std::optional<BookError> last_error() const noexcept { return last_error_; }
  [[nodiscard]] UpdateId last_update_id() const noexcept { return last_update_id_; }
  [[nodiscard]] const KnownRange& known_range() const noexcept { return known_range_; }

  [[nodiscard]] std::optional<Level> best_bid() const noexcept;
  [[nodiscard]] std::optional<Level> best_ask() const noexcept;
  /// (best bid + best ask) / 2 in ticks. Empty if either side is empty.
  [[nodiscard]] std::optional<double> mid_ticks() const noexcept;
  [[nodiscard]] std::optional<PriceTicks> spread() const noexcept;
  [[nodiscard]] std::optional<double> spread_bps() const noexcept;

  [[nodiscard]] QtyLots quantity_at(Side side, PriceTicks price) const noexcept;
  [[nodiscard]] std::size_t level_count(Side side) const noexcept;

  /// Best n levels: bids high to low, asks low to high.
  [[nodiscard]] std::vector<Level> top(Side side, std::size_t n) const;
  /// Best n price buckets. Bids round down and asks round up, so grouping never
  /// makes the two sides overlap. `width` must be positive.
  [[nodiscard]] std::vector<Level> aggregate(Side side, PriceTicks width, std::size_t n) const;
  /// Total quantity from the best price out to `limit`, inclusive.
  [[nodiscard]] DepthSum depth_to_price(Side side, PriceTicks limit) const noexcept;
  /// Distance in bps from mid to the nearer edge of the known range. Empty if
  /// there is no mid, or if neither edge is bounded.
  [[nodiscard]] std::optional<double> coverage_bps() const noexcept;

  /// Hash of the update ID and every level. Equal books have equal digests.
  [[nodiscard]] std::uint64_t digest() const noexcept;

  /// Level-by-level comparison over the prices both books fully know.
  [[nodiscard]] static BookComparison compare(const OrderBook& a, const OrderBook& b);

  [[nodiscard]] const Bids& bids() const noexcept { return bids_; }
  [[nodiscard]] const Asks& asks() const noexcept { return asks_; }

 private:
  Err<BookError> fail(BookError error) noexcept;

  Bids bids_;
  Asks asks_;
  UpdateId last_update_id_{};
  KnownRange known_range_;
  bool valid_{false};
  std::optional<BookError> last_error_;
};

}  // namespace obl
