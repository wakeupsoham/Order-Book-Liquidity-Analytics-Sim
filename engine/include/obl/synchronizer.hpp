#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <string_view>
#include <variant>
#include <vector>

#include "obl/events.hpp"
#include "obl/order_book.hpp"
#include "obl/types.hpp"

namespace obl {

enum class SyncState : std::uint8_t {
  Connecting,
  Buffering,
  Syncing,
  Live,
  Stale,
  Resyncing,
  Error,
};
[[nodiscard]] std::string_view to_string(SyncState state) noexcept;

enum class Reason : std::uint8_t {
  SocketOpened,
  SnapshotReceived,
  SnapshotTooOld,
  SnapshotRejected,
  SnapshotFailed,
  SnapshotTimeout,
  Bridged,
  DataTimeout,
  DataResumed,
  SequenceGap,
  InvalidEvent,
  LockedOrCrossed,
  TooManyLevels,
  BufferOverflow,
  AuditMismatch,
  ConnectionLost,
  ConnectTimeout,
  RetryElapsed,
  RetriesExhausted,
};
[[nodiscard]] std::string_view to_string(Reason reason) noexcept;

struct Transition {
  SyncState from;
  SyncState to;
  Reason reason;
  MonoNs at;
};

/// Open a connection, closing any earlier one. Answer with on_connected() or
/// on_disconnected() carrying the same conn_id.
struct ConnectAction {
  std::uint64_t conn_id;
};

/// Fetch a REST depth snapshot. Answer with on_snapshot() or
/// on_snapshot_failed() carrying the same request_id.
struct SnapshotAction {
  std::uint64_t request_id;
  bool refresh;  ///< true if the book is live and this only audits/extends it
};

using Action = std::variant<ConnectAction, SnapshotAction>;

/// Everything one input caused, in order.
struct Step {
  std::vector<Transition> transitions;
  std::vector<Action> actions;
};

inline constexpr MonoNs kMillisecond = 1'000'000;
inline constexpr MonoNs kSecond = 1'000 * kMillisecond;

struct SyncConfig {
  MonoNs stale_after = 2 * kSecond;       ///< LIVE -> STALE after this much silence
  MonoNs reconnect_after = 15 * kSecond;  ///< give up on a silent connection
  MonoNs connect_timeout = 15 * kSecond;
  MonoNs snapshot_timeout = 10 * kSecond;
  MonoNs backoff_base = 1 * kSecond;
  MonoNs backoff_max = 30 * kSecond;
  MonoNs error_retry = 60 * kSecond;
  MonoNs stable_after = 10 * kSecond;  ///< LIVE this long clears the failure count
  int max_failures = 8;                ///< consecutive failures before ERROR
  std::size_t max_buffered = 1'200;    ///< about 2 minutes at 100 ms
  std::size_t history = 300;           ///< events kept to bridge refreshes, ~30 s

  MonoNs refresh_interval = 600 * kSecond;    ///< routine audit cadence
  MonoNs min_refresh_spacing = 30 * kSecond;  ///< floor when coverage is low
  double min_coverage_bps = 100.0;            ///< refresh early below this
};

struct SyncStats {
  std::uint64_t events_applied{};
  std::uint64_t events_ignored_old{};
  std::uint64_t events_ignored_state{};  ///< arrived when no book was being built
  std::uint64_t events_rejected{};       ///< refused upstream by validation
  std::uint64_t sequence_gaps{};
  std::uint64_t resyncs{};
  std::uint64_t responses_ignored{};  ///< late or unknown request/connection IDs
  std::uint64_t refreshes_ok{};
  std::uint64_t refreshes_failed{};
  std::uint64_t audit_mismatches{};
};

/// Keeps one symbol's book synchronized with a snapshot-plus-diffs feed.
///
/// Performs no I/O and reads no clock: every input carries its time, and work
/// for the outside world is returned as Actions. The same inputs therefore
/// always produce the same states and books, which is what replay relies on.
/// Timeouts are only evaluated in on_tick(), so call it regularly (~100 ms).
class BookSynchronizer {
 public:
  explicit BookSynchronizer(SyncConfig config = {});

  /// Must be called once, before any other input.
  Step start(MonoNs now);
  Step on_connected(std::uint64_t conn_id, MonoNs now);
  /// Covers both a failed connection attempt and the loss of an open one.
  Step on_disconnected(std::uint64_t conn_id, MonoNs now);
  Step on_depth(DepthDiff diff, MonoNs now);
  /// A depth message arrived but failed validation, so an update is missing.
  Step on_depth_rejected(MonoNs now);
  Step on_snapshot(std::uint64_t request_id, DepthSnapshot snapshot, MonoNs now);
  Step on_snapshot_failed(std::uint64_t request_id, MonoNs now);
  Step on_tick(MonoNs now);

  [[nodiscard]] SyncState state() const noexcept { return state_; }
  /// The explicit validity flag: true only while LIVE.
  [[nodiscard]] bool valid() const noexcept { return state_ == SyncState::Live; }
  /// The book, or nullptr unless it is LIVE.
  [[nodiscard]] const OrderBook* live_book() const noexcept;
  /// The book while LIVE or STALE. Callers must label STALE data as such.
  [[nodiscard]] const OrderBook* last_known_book() const noexcept;
  [[nodiscard]] const SyncStats& stats() const noexcept { return stats_; }

 private:
  struct Request {
    std::uint64_t id;
    MonoNs deadline;
    bool refresh;
  };

  Step finish();
  void advance_clock(MonoNs now) noexcept;
  void transition(SyncState to, Reason reason);

  [[nodiscard]] MonoNs backoff() const noexcept;
  bool record_failure();  ///< false once retries are exhausted and ERROR entered
  void discard_book();
  void begin_connect(Reason reason, MonoNs delay);
  void issue_connect();
  void reconnect(Reason reason);
  void resync(Reason reason);
  void begin_buffering(Reason reason);
  void request_snapshot(bool refresh);
  void snapshot_problem(Reason reason);
  void bridge(const DepthSnapshot& snapshot);
  void go_live(Reason reason);
  void remember(DepthDiff diff);
  void apply_live(DepthDiff diff);
  void maybe_refresh();
  void try_finish_refresh();
  void refresh_failed();

  SyncConfig config_;
  SyncStats stats_;
  Step step_;
  SyncState state_{SyncState::Connecting};
  bool started_{false};
  MonoNs now_{};

  std::uint64_t conn_id_{};
  std::uint64_t next_request_id_{1};
  int failures_{};
  std::optional<MonoNs> retry_at_;          ///< pending delayed step in this state
  std::optional<MonoNs> connect_deadline_;  ///< set while a connect is in flight
  std::optional<Request> request_;
  MonoNs last_data_at_{};
  MonoNs live_since_{};
  MonoNs last_snapshot_at_{};

  OrderBook book_;
  std::deque<DepthDiff> buffer_;   ///< events held until a snapshot bridges them
  std::deque<DepthDiff> history_;  ///< recently applied, contiguous, bounded
  std::optional<DepthSnapshot> pending_refresh_;
};

}  // namespace obl
