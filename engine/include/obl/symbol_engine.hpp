#pragma once

#include <cstdint>
#include <optional>
#include <vector>

#include "obl/analytics.hpp"
#include "obl/heatmap.hpp"
#include "obl/synchronizer.hpp"

namespace obl {

/// Everything for one symbol: a synchronized book, its metrics and its events.
///
/// Forwards each input to the synchronizer, works out what that did to the book
/// and tells the analytics. Like the synchronizer, it is deterministic: no
/// clock, no I/O, one owner.
class SymbolEngine {
 public:
  /// Without a heat map configuration none is sampled. With one, collect its
  /// columns regularly: they are kept until taken.
  explicit SymbolEngine(SyncConfig sync = {}, AnalyticsConfig analytics = {},
                        std::optional<HeatmapConfig> heatmap = std::nullopt);

  Step start(MonoNs now);
  Step on_connected(std::uint64_t conn_id, MonoNs now);
  Step on_disconnected(std::uint64_t conn_id, MonoNs now);
  Step on_depth(DepthDiff diff, MonoNs now);
  Step on_depth_rejected(MonoNs now);
  Step on_snapshot(std::uint64_t request_id, DepthSnapshot snapshot, MonoNs now);
  Step on_snapshot_failed(std::uint64_t request_id, MonoNs now);
  Step on_tick(MonoNs now);
  void on_trade(const Trade& trade, MonoNs now);
  void on_quote(const Quote& quote, MonoNs now);

  [[nodiscard]] const BookSynchronizer& sync() const noexcept { return sync_; }
  [[nodiscard]] const Analytics& analytics() const noexcept { return analytics_; }
  [[nodiscard]] AnalyticsSnapshot metrics() {
    return analytics_.snapshot(sync_.live_book(), now_);
  }
  /// Events since the last call. Uncollected events are kept, so collect them.
  [[nodiscard]] std::vector<LiquidityEvent> take_events() {
    return analytics_.take_events();
  }
  [[nodiscard]] std::vector<HeatmapColumn> take_heatmap_columns() {
    return heatmap_ ? heatmap_->take_columns() : std::vector<HeatmapColumn>{};
  }

 private:
  void advance_clock(MonoNs now);
  Step after(Step step);

  BookSynchronizer sync_;
  Analytics analytics_;
  std::optional<HeatmapSampler> heatmap_;
  MonoNs now_{};
  std::uint64_t refreshes_seen_{};
};

}  // namespace obl
