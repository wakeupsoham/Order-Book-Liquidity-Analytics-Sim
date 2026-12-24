#pragma once

// Metrics built from trades and best-quote changes over a rolling window.

#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>

#include "obl/events.hpp"
#include "obl/rolling.hpp"
#include "obl/types.hpp"

namespace obl {

struct TradeFlowStats {
  std::int64_t buy_qty{};   ///< lots bought by aggressors
  std::int64_t sell_qty{};  ///< lots sold by aggressors
  std::uint64_t buy_count{};
  std::uint64_t sell_count{};
  std::uint64_t large_count{};
  std::optional<double> mean_qty;   ///< lots per trade
  std::optional<double> imbalance;  ///< (buy - sell) / (buy + sell)
};

/// Aggressive volume over a window. Integer sums, so nothing drifts.
class TradeFlow {
 public:
  explicit TradeFlow(MonoNs window) : window_(window) {}

  void push(MonoNs now, const Trade& trade, bool large);
  void expire(MonoNs now);
  [[nodiscard]] TradeFlowStats stats() const noexcept;
  [[nodiscard]] std::size_t count() const noexcept { return trades_.size(); }
  [[nodiscard]] double mean_qty() const noexcept;

 private:
  struct Entry {
    MonoNs at;
    std::int64_t qty;
    bool buy;
    bool large;
  };
  MonoNs window_;
  std::deque<Entry> trades_;
  Int128 buy_{};
  Int128 sell_{};
  std::uint64_t buys_{};
  std::uint64_t large_{};
};

/// Contribution of one best-quote change to order flow imbalance, following
/// Cont, Kukanov and Stoikov (2014). Positive means net buying pressure: bids
/// added or raised, or asks removed or raised.
[[nodiscard]] std::int64_t ofi_contribution(const Level& bid0, const Level& ask0, const Level& bid1,
                                            const Level& ask1) noexcept;

struct OfiStats {
  std::int64_t ofi{};  ///< lots
  std::uint64_t updates{};
  /// OFI divided by average best-level depth: how many times over the touch was
  /// replenished or depleted, comparable across symbols.
  std::optional<double> normalized;
};

class OrderFlowImbalance {
 public:
  explicit OrderFlowImbalance(MonoNs window) : window_(window) {}

  void push(MonoNs now, std::int64_t contribution, std::int64_t best_depth_sum);
  void expire(MonoNs now);
  [[nodiscard]] OfiStats stats() const noexcept;

 private:
  struct Entry {
    MonoNs at;
    std::int64_t contribution;
    std::int64_t depth;  ///< best bid quantity + best ask quantity
  };
  MonoNs window_;
  std::deque<Entry> entries_;
  Int128 ofi_{};
  Int128 depth_{};
};

}  // namespace obl
