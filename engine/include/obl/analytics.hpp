#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include "obl/detector.hpp"
#include "obl/events.hpp"
#include "obl/flow.hpp"
#include "obl/metrics.hpp"
#include "obl/order_book.hpp"
#include "obl/rolling.hpp"

namespace obl {

/// Increase when the same inputs would produce different events, so that old
/// recordings are not reported as corrupt.
inline constexpr int kAnalyticsVersion = 1;

struct AnalyticsConfig {
  MetricsConfig metrics;
  DetectorConfig detector;
  /// Price bucket widths in ticks, each watched by its own detector. 1 inspects
  /// single levels. 0 picks a round number near `auto_bucket_bps` when the first
  /// book arrives. Widths that turn out equal are watched once.
  std::vector<std::int64_t> bucket_ticks{0, 1};
  double auto_bucket_bps = 0.5;
  std::vector<std::int64_t> windows_s{10, 60, 300};
  std::int64_t sample_ms = 100;    ///< cadence for spread, imbalance, concentration
  std::int64_t return_ms = 1'000;  ///< spacing of mid returns for volatility
  std::size_t rolling_levels = 10; ///< depth of the imbalance that is averaged
  double concentration_band_bps = 50.0;
  double large_trade_multiple = 10.0;       ///< times the mean over the longest window
  std::size_t large_trade_min_history = 30; ///< trades needed before any is "large"
};
void validate(const AnalyticsConfig& config);

struct WindowMetrics {
  std::int64_t window_s{};
  /// Share of the window with a valid book. Read low coverage with care.
  double coverage{};
  std::optional<double> spread_bps_mean;
  std::optional<double> spread_bps_stddev;
  /// Square root of the sum of squared returns over the window. Not annualized.
  std::optional<double> realized_vol_bps;
  std::optional<double> imbalance_mean;
  std::optional<double> imbalance_stddev;
  std::optional<double> concentration_mean;  ///< HHI, averaged over both sides
  TradeFlowStats trades;
  OfiStats ofi;
};

struct DetectorView {
  std::int64_t bucket_ticks{};
  /// Quantities that currently count as unusual; empty while warming up.
  std::optional<QtyLots> significant_qty;
  std::optional<QtyLots> large_qty;
  std::vector<Wall> walls;
  DetectorStats stats;
};

struct AnalyticsSnapshot {
  std::optional<BookMetrics> book;  ///< empty unless the book is LIVE
  std::optional<Concentration> bid_concentration;
  std::optional<Concentration> ask_concentration;
  std::vector<WindowMetrics> windows;
  std::vector<DetectorView> detectors;  ///< empty before the first book
};

/// 1, 2 or 5 times a power of ten: the largest that is not above `x`, or 1.
[[nodiscard]] std::int64_t round_step(double x) noexcept;

/// All metrics and event detection for one symbol. Reads no clock.
class Analytics {
 public:
  explicit Analytics(AnalyticsConfig config);

  void on_book_reset(const OrderBook& book, MonoNs now);
  void on_book_lost();
  void on_book_rebased(const OrderBook& book);
  void on_book_change(const OrderBook& book, const std::vector<LevelDelta>& deltas,
                      std::int64_t exchange_ts_us, MonoNs now);
  void on_trade(const Trade& trade, MonoNs now);
  void on_quote(const Quote& quote, MonoNs now);
  /// Quotes were missed, so the next one must not be compared with the last.
  void on_feed_restarted() noexcept { last_quote_.reset(); }
  /// `live` is null unless the book is LIVE.
  void on_time(const OrderBook* live, MonoNs now);

  [[nodiscard]] AnalyticsSnapshot snapshot(const OrderBook* live, MonoNs now);
  /// Events since the last call, in time order.
  [[nodiscard]] std::vector<LiquidityEvent> take_events();
  [[nodiscard]] const std::vector<LiquidityDetector>& detectors() const noexcept {
    return detectors_;
  }
  [[nodiscard]] std::uint64_t trades_rejected() const noexcept { return trades_rejected_; }
  /// Hash of all events and exact flow totals, for checking replays.
  [[nodiscard]] std::uint64_t digest() const noexcept;

 private:
  struct Window {
    explicit Window(MonoNs length)
        : spread(length), squared_returns(length), imbalance(length), concentration(length),
          trades(length), ofi(length) {}
    RollingMoments spread;
    RollingMoments squared_returns;
    RollingMoments imbalance;
    RollingMoments concentration;
    TradeFlow trades;
    OrderFlowImbalance ofi;
  };

  void create_detectors(double mid);
  [[nodiscard]] std::optional<double> mean_hhi(const OrderBook& book) const;

  AnalyticsConfig config_;
  std::vector<LiquidityDetector> detectors_;
  std::vector<Window> windows_;
  std::size_t longest_{};
  std::optional<Quote> last_quote_;
  std::optional<MonoNs> next_sample_;
  std::optional<MonoNs> next_return_;
  std::optional<double> last_mid_;
  std::uint64_t trades_rejected_{};
  std::uint64_t total_buy_{};
  std::uint64_t total_sell_{};
  std::uint64_t total_ofi_{};
};

}  // namespace obl
