#pragma once

// Liquidity event detection from aggregated depth and trades.
//
// Everything here is inference. The feed gives the total quantity at a price
// every 100 ms; it never says which order changed or why. Event names and
// fields are worded accordingly, and docs/ANALYTICS_METHODOLOGY.md lists what
// each one cannot establish.

#include <compare>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

#include "obl/events.hpp"
#include "obl/order_book.hpp"
#include "obl/rolling.hpp"
#include "obl/types.hpp"

namespace obl {

enum class EventType : std::uint8_t {
  LargeWall,
  WallEnded,
  LiquidityAddition,
  LiquidityWithdrawal,
  PossibleMigration,
  PotentialSpoofingLikePattern,
  LiquidityAbsorption,
};
[[nodiscard]] std::string_view to_string(EventType type) noexcept;

/// What a decrease most resembles, judged only by how much of it traded.
enum class Cause : std::uint8_t {
  None,
  LikelyConsumed,
  LikelyCancelled,
  Mixed,
  LeftBand,  ///< price moved away; the liquidity itself may be unchanged
  BookLost,  ///< synchronization was lost, so the outcome is unknown
};
[[nodiscard]] std::string_view to_string(Cause cause) noexcept;

struct LiquidityEvent {
  EventType type{};
  std::int64_t bucket_ticks{};         ///< width of the price buckets it was seen in
  Side side{};
  PriceTicks price;                    ///< bucket nearest the spread edge
  std::optional<PriceTicks> to_price;  ///< PossibleMigration: destination bucket
  std::int64_t at_us{};                ///< exchange time
  QtyLots qty;                         ///< size of the change, or of the wall
  QtyLots remaining;                   ///< displayed in the bucket afterwards
  QtyLots executed;                    ///< traded against it
  QtyLots threshold;                   ///< size that counted as significant
  Cause cause{Cause::None};
  bool emptied{};                      ///< the whole bucket disappeared
  std::int64_t duration_us{};
  std::uint32_t count{};               ///< similar episodes, for spoofing-like patterns
  std::optional<double> score;         ///< 0..1, documented per type
};

struct DetectorConfig {
  double band_bps = 50.0;            ///< only watch this close to mid
  std::int64_t holdback_ms = 250;    ///< wait this long for late trades

  std::size_t baseline_s = 300;      ///< history that defines a normal size
  std::size_t warmup_s = 30;         ///< no events until this much is seen
  double significant_quantile = 0.95;
  double large_quantile = 0.99;
  std::int64_t min_qty = 0;          ///< absolute floor in lots for both
  double local_ratio = 3.0;          ///< a wall also exceeds this many times...
  std::size_t local_neighbours = 5;  ///< ...the median of this many buckets each side

  std::int64_t wall_persistence_ms = 2'000;
  double wall_exit_ratio = 0.5;      ///< a wall ends below this share of its peak
  double consumed_ratio = 0.8;       ///< traded share above which it was consumed
  double cancelled_ratio = 0.2;      ///< traded share below which it was cancelled

  std::int64_t migration_window_ms = 1'000;
  double migration_distance_bps = 5.0;
  double migration_similarity = 0.7;
  std::int64_t migration_baseline_ms = 60'000;  ///< history that shows how common matches are
  double migration_min_score = 0.95;

  std::int64_t spoof_max_life_ms = 10'000;
  double spoof_max_executed = 0.1;
  double spoof_max_mid_move_bps = 1.0;
  double spoof_zone_bps = 10.0;
  std::int64_t spoof_lookback_ms = 300'000;
  std::uint32_t spoof_min_repeats = 3;
  double spoof_min_excess = 2.0;     ///< repeats relative to an even spread over the band
  std::int64_t spoof_cooldown_ms = 30'000;

  double absorption_volume_ratio = 1.0;  ///< traded, relative to displayed at start
  double absorption_retained = 0.7;      ///< displayed at the end, likewise
  double absorption_flow_share = 0.2;    ///< of recent aggressive volume on that side
  std::int64_t absorption_gap_ms = 5'000;
  std::int64_t absorption_window_ms = 30'000;
};
void validate(const DetectorConfig& config);

/// A large bucket that has persisted and is still there.
struct Wall {
  std::int64_t bucket_ticks{};
  Side side{};
  PriceTicks price;
  QtyLots qty;
  QtyLots peak;
  QtyLots executed;
  std::int64_t opened_us{};
};

/// Change in displayed quantity at one price, in one depth event.
struct LevelDelta {
  Side side;
  PriceTicks price;
  std::int64_t delta;
};

struct DetectorStats {
  std::uint64_t changes{};
  std::uint64_t trades_matched{};
  std::uint64_t trades_late{};   ///< arrived after their interval was finished
  std::uint64_t view_errors{};   ///< internal inconsistency; must stay zero
};

/// Classifies liquidity changes for one symbol.
///
/// Works on its own copy of the book, bucketed by price and running `holdback_ms`
/// behind, so that each change is seen together with the trades of its interval.
/// A trade belongs to the first depth event whose exchange time is not earlier
/// than the trade's.
class LiquidityDetector {
 public:
  /// `bucket_ticks` is the bucket width; 1 inspects individual levels.
  LiquidityDetector(DetectorConfig config, std::int64_t bucket_ticks);

  /// A new, synchronized book. Size baselines survive; open episodes do not.
  void reset(const OrderBook& book);
  /// The book is no longer trustworthy.
  void lose_book();
  /// The book was replaced by a verified, re-centred copy of itself.
  void rebase(const OrderBook& book);

  void on_change(const std::vector<LevelDelta>& deltas, double mid, std::int64_t exchange_ts_us,
                 MonoNs now);
  void on_trade(const Trade& trade);
  /// Finish every change whose holdback has passed.
  void advance(MonoNs now);

  [[nodiscard]] std::vector<LiquidityEvent> take_events();
  /// Hash of every event so far, ignoring floating-point scores.
  [[nodiscard]] std::uint64_t digest() const noexcept { return digest_; }
  [[nodiscard]] const DetectorStats& stats() const noexcept { return stats_; }
  [[nodiscard]] std::int64_t bucket_ticks() const noexcept { return width_; }
  /// From the delayed view. Adding the changes still held back gives the live book.
  [[nodiscard]] std::vector<Wall> walls() const;
  [[nodiscard]] QtyLots bucket_qty(Side side, PriceTicks bucket) const;
  /// Quantity thresholds, or empty while warming up.
  [[nodiscard]] std::optional<QtyLots> significant_qty() const noexcept;
  [[nodiscard]] std::optional<QtyLots> large_qty() const noexcept;

 private:
  struct Key {
    Side side;
    PriceTicks price;
    friend auto operator<=>(const Key&, const Key&) = default;
  };
  struct Pending {
    std::vector<std::pair<Key, std::int64_t>> deltas;
    double mid;
    std::int64_t at_us;
    MonoNs due;
  };
  struct PendingTrade {
    Key key;
    std::int64_t qty;
    std::int64_t at_us;
  };
  struct Flow {
    std::int64_t delta{};
    std::int64_t executed{};
  };
  /// The life of one unusually large bucket.
  struct Track {
    std::int64_t opened_us;
    double opened_mid;
    bool appeared;  ///< seen arriving, rather than already there when noticed
    std::int64_t peak;
    std::int64_t threshold;
    std::int64_t executed{};
    std::int64_t withdrawn{};
    bool announced{};
  };
  struct Movement {
    Key key;
    std::int64_t qty;
    std::int64_t at_us;
  };
  struct ShortLived {
    Key key;
    std::int64_t closed_us;
  };
  struct Absorption {
    std::int64_t started_us;
    std::int64_t last_us;
    std::int64_t start_qty;
    std::int64_t executed{};
    bool reported{};
  };
  using View = std::map<Key, std::int64_t>;

  void rebuild_view(const OrderBook& book);
  void finish(const Pending& change);
  void apply_flow(const Key& key, const Flow& flow);
  void report_change(const Key& key, const Flow& flow, std::int64_t after);
  void match_migration(const Movement& moved, bool appeared);
  [[nodiscard]] double expected_matches(const std::deque<Movement>& history, const Movement& moved,
                                        double similarity, double distance) const;
  [[nodiscard]] double band_share(const Key& key, double radius_bps) const noexcept;
  void update_track(const Key& key, const Flow& flow, std::int64_t after);
  void close_track(std::map<Key, Track>::iterator it, Cause cause, std::int64_t remaining);
  void consider_spoofing(const Key& key, const Track& track, double executed_share);
  void maybe_open_track(const Key& key, std::int64_t qty, bool appeared);
  void update_absorption(const Key& key, const Flow& flow, std::int64_t before,
                         std::int64_t after);
  void once_per_second();
  void announce_and_prune_tracks();

  [[nodiscard]] bool warm() const noexcept { return large_ > 0; }
  [[nodiscard]] bool in_band(const Key& key) const noexcept;
  [[nodiscard]] double distance_bps(PriceTicks a, PriceTicks b) const noexcept;
  [[nodiscard]] Cause cause_of(std::int64_t executed, std::int64_t total) const noexcept;
  [[nodiscard]] bool stands_out(const Key& key, std::int64_t qty) const;
  void emit(LiquidityEvent event);

  DetectorConfig config_;
  DetectorStats stats_;
  std::int64_t width_;
  std::uint64_t digest_ = 0xcbf29ce484222325ULL;
  std::vector<LiquidityEvent> events_;

  bool active_{};
  View view_;
  std::deque<Pending> pending_;
  std::deque<PendingTrade> trades_;
  std::int64_t now_us_{};  ///< exchange time of the change being finished
  double mid_{};

  RollingQuantile sizes_;
  std::optional<std::int64_t> last_sample_us_;
  std::int64_t significant_{};
  std::int64_t large_{};
  std::int64_t typical_{};

  std::map<Key, Track> tracks_;
  std::deque<Movement> gone_;          ///< not yet matched, within the window
  std::deque<Movement> arrived_;
  std::deque<Movement> gone_history_;  ///< all of them, over the baseline
  std::deque<Movement> arrived_history_;
  std::optional<std::int64_t> history_since_us_;
  std::deque<ShortLived> short_lived_;
  std::deque<std::pair<Key, std::int64_t>> spoof_reported_;
  std::map<Key, Absorption> absorptions_;
  std::deque<PendingTrade> recent_flow_;
  Int128 flow_volume_[2]{};
};

}  // namespace obl
