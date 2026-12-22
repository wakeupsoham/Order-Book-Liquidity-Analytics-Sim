#include "obl/synchronizer.hpp"

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace obl {
namespace {

Reason reason_for(BookError error) noexcept {
  switch (error) {
    case BookError::SequenceGap: return Reason::SequenceGap;
    case BookError::LockedOrCrossed: return Reason::LockedOrCrossed;
    case BookError::TooManyLevels: return Reason::TooManyLevels;
    default: return Reason::InvalidEvent;
  }
}

}  // namespace

std::string_view to_string(SyncState state) noexcept {
  switch (state) {
    case SyncState::Connecting: return "CONNECTING";
    case SyncState::Buffering: return "BUFFERING";
    case SyncState::Syncing: return "SYNCING";
    case SyncState::Live: return "LIVE";
    case SyncState::Stale: return "STALE";
    case SyncState::Resyncing: return "RESYNCING";
    case SyncState::Error: return "ERROR";
  }
  return "UNKNOWN";
}

std::string_view to_string(Reason reason) noexcept {
  switch (reason) {
    case Reason::SocketOpened: return "SOCKET_OPENED";
    case Reason::SnapshotReceived: return "SNAPSHOT_RECEIVED";
    case Reason::SnapshotTooOld: return "SNAPSHOT_TOO_OLD";
    case Reason::SnapshotRejected: return "SNAPSHOT_REJECTED";
    case Reason::SnapshotFailed: return "SNAPSHOT_FAILED";
    case Reason::SnapshotTimeout: return "SNAPSHOT_TIMEOUT";
    case Reason::Bridged: return "BRIDGED";
    case Reason::DataTimeout: return "DATA_TIMEOUT";
    case Reason::DataResumed: return "DATA_RESUMED";
    case Reason::SequenceGap: return "SEQUENCE_GAP";
    case Reason::InvalidEvent: return "INVALID_EVENT";
    case Reason::LockedOrCrossed: return "LOCKED_OR_CROSSED";
    case Reason::TooManyLevels: return "TOO_MANY_LEVELS";
    case Reason::BufferOverflow: return "BUFFER_OVERFLOW";
    case Reason::AuditMismatch: return "AUDIT_MISMATCH";
    case Reason::ConnectionLost: return "CONNECTION_LOST";
    case Reason::ConnectTimeout: return "CONNECT_TIMEOUT";
    case Reason::RetryElapsed: return "RETRY_ELAPSED";
    case Reason::RetriesExhausted: return "RETRIES_EXHAUSTED";
  }
  return "UNKNOWN";
}

BookSynchronizer::BookSynchronizer(SyncConfig config) : config_(config) {
  if (config_.max_failures < 1 || config_.max_buffered == 0 || config_.history == 0 ||
      config_.backoff_base <= 0 || config_.backoff_max < config_.backoff_base ||
      config_.stale_after <= 0 || config_.reconnect_after <= config_.stale_after) {
    throw std::invalid_argument("BookSynchronizer: inconsistent configuration");
  }
}

// --- Public inputs ---------------------------------------------------------

Step BookSynchronizer::start(MonoNs now) {
  if (started_) throw std::logic_error("BookSynchronizer::start() called twice");
  started_ = true;
  now_ = now;
  issue_connect();
  return finish();
}

Step BookSynchronizer::on_connected(std::uint64_t conn_id, MonoNs now) {
  advance_clock(now);
  if (state_ != SyncState::Connecting || conn_id != conn_id_ || !connect_deadline_) {
    ++stats_.responses_ignored;
    return finish();
  }
  connect_deadline_.reset();
  begin_buffering(Reason::SocketOpened);
  return finish();
}

Step BookSynchronizer::on_disconnected(std::uint64_t conn_id, MonoNs now) {
  advance_clock(now);
  // While CONNECTING without a deadline we are waiting out a backoff, so the
  // connection being reported has already been written off.
  const bool written_off = state_ == SyncState::Connecting && !connect_deadline_;
  if (conn_id != conn_id_ || written_off || state_ == SyncState::Error) {
    ++stats_.responses_ignored;
    return finish();
  }
  reconnect(Reason::ConnectionLost);
  return finish();
}

Step BookSynchronizer::on_depth(DepthDiff diff, MonoNs now) {
  advance_clock(now);
  switch (state_) {
    case SyncState::Connecting:
    case SyncState::Resyncing:
    case SyncState::Error:
      ++stats_.events_ignored_state;
      break;

    case SyncState::Buffering:
      last_data_at_ = now_;
      if (buffer_.size() >= config_.max_buffered) {
        resync(Reason::BufferOverflow);
        break;
      }
      buffer_.push_back(std::move(diff));
      // The snapshot is requested only once an event is held, so there is
      // always a first update ID to compare the snapshot against.
      if (!request_ && !retry_at_) request_snapshot(false);
      break;

    case SyncState::Syncing:
    case SyncState::Live:
    case SyncState::Stale:
      apply_live(std::move(diff));
      break;
  }
  return finish();
}

Step BookSynchronizer::on_depth_rejected(MonoNs now) {
  advance_clock(now);
  ++stats_.events_rejected;
  switch (state_) {
    case SyncState::Buffering:
    case SyncState::Syncing:
    case SyncState::Live:
    case SyncState::Stale:
      // The next event would expose the gap, but the book is already wrong.
      resync(Reason::InvalidEvent);
      break;
    case SyncState::Connecting:
    case SyncState::Resyncing:
    case SyncState::Error:
      break;
  }
  return finish();
}

Step BookSynchronizer::on_snapshot(std::uint64_t request_id, DepthSnapshot snapshot, MonoNs now) {
  advance_clock(now);
  if (!request_ || request_->id != request_id) {
    ++stats_.responses_ignored;
    return finish();
  }
  const bool refresh = request_->refresh;
  request_.reset();
  if (refresh) {
    pending_refresh_ = std::move(snapshot);
    try_finish_refresh();
  } else {
    bridge(snapshot);
  }
  return finish();
}

Step BookSynchronizer::on_snapshot_failed(std::uint64_t request_id, MonoNs now) {
  advance_clock(now);
  if (!request_ || request_->id != request_id) {
    ++stats_.responses_ignored;
    return finish();
  }
  const bool refresh = request_->refresh;
  request_.reset();
  if (refresh) {
    refresh_failed();
  } else {
    snapshot_problem(Reason::SnapshotFailed);
  }
  return finish();
}

Step BookSynchronizer::on_tick(MonoNs now) {
  advance_clock(now);
  const bool retry_due = retry_at_ && now_ >= *retry_at_;
  const MonoNs silence = now_ - last_data_at_;

  switch (state_) {
    case SyncState::Connecting:
      if (retry_due) {
        issue_connect();
      } else if (connect_deadline_ && now_ >= *connect_deadline_) {
        reconnect(Reason::ConnectTimeout);
      }
      break;

    case SyncState::Buffering:
      if (silence >= config_.reconnect_after) {
        reconnect(Reason::DataTimeout);
      } else if (request_ && now_ >= request_->deadline) {
        request_.reset();
        snapshot_problem(Reason::SnapshotTimeout);
      } else if (retry_due) {
        retry_at_.reset();
        request_snapshot(false);
      }
      break;

    case SyncState::Syncing:
      // Also bounds the wait for a snapshot whose ID the stream never reaches.
      if (silence >= config_.reconnect_after ||
          now_ - last_snapshot_at_ >= config_.reconnect_after) {
        reconnect(Reason::DataTimeout);
      }
      break;

    case SyncState::Live:
      if (silence >= config_.stale_after) {
        request_.reset();
        pending_refresh_.reset();
        transition(SyncState::Stale, Reason::DataTimeout);
        break;
      }
      if (now_ - live_since_ >= config_.stable_after) failures_ = 0;
      if (request_ && now_ >= request_->deadline) {
        request_.reset();
        refresh_failed();
      } else if (pending_refresh_ && now_ - last_snapshot_at_ >= 2 * config_.snapshot_timeout) {
        refresh_failed();  // the stream never caught up with this snapshot
      }
      maybe_refresh();
      break;

    case SyncState::Stale:
      if (silence >= config_.reconnect_after) reconnect(Reason::DataTimeout);
      break;

    case SyncState::Resyncing:
      if (retry_due) begin_buffering(Reason::RetryElapsed);
      break;

    case SyncState::Error:
      if (retry_due) {
        // One more failure returns straight to ERROR; a stable LIVE clears it.
        failures_ = config_.max_failures - 1;
        begin_connect(Reason::RetryElapsed, 0);
      }
      break;
  }
  return finish();
}

const OrderBook* BookSynchronizer::live_book() const noexcept {
  return state_ == SyncState::Live ? &book_ : nullptr;
}

const OrderBook* BookSynchronizer::last_known_book() const noexcept {
  return state_ == SyncState::Live || state_ == SyncState::Stale ? &book_ : nullptr;
}

// --- Plumbing --------------------------------------------------------------

Step BookSynchronizer::finish() { return std::exchange(step_, Step{}); }

void BookSynchronizer::advance_clock(MonoNs now) noexcept { now_ = std::max(now_, now); }

void BookSynchronizer::transition(SyncState to, Reason reason) {
  step_.transitions.push_back({state_, to, reason, now_});
  state_ = to;
}

/// Delay before the next attempt. The first failure retries at once, because
/// isolated gaps and scheduled disconnects are normal.
MonoNs BookSynchronizer::backoff() const noexcept {
  if (failures_ <= 1) return 0;
  MonoNs delay = config_.backoff_base;
  for (int i = 2; i < failures_ && delay < config_.backoff_max; ++i) delay *= 2;
  return std::min(delay, config_.backoff_max);
}

bool BookSynchronizer::record_failure() {
  ++failures_;
  if (failures_ < config_.max_failures) return true;
  discard_book();
  connect_deadline_.reset();
  retry_at_ = now_ + config_.error_retry;
  transition(SyncState::Error, Reason::RetriesExhausted);
  return false;
}

void BookSynchronizer::discard_book() {
  book_.reset();
  buffer_.clear();
  history_.clear();
  pending_refresh_.reset();
  request_.reset();
  retry_at_.reset();
}

// --- Connecting ------------------------------------------------------------

void BookSynchronizer::issue_connect() {
  retry_at_.reset();
  ++conn_id_;
  connect_deadline_ = now_ + config_.connect_timeout;
  step_.actions.emplace_back(ConnectAction{conn_id_});
}

void BookSynchronizer::begin_connect(Reason reason, MonoNs delay) {
  discard_book();
  connect_deadline_.reset();
  if (state_ != SyncState::Connecting) transition(SyncState::Connecting, reason);
  if (delay == 0) {
    issue_connect();
  } else {
    retry_at_ = now_ + delay;
  }
}

/// The connection is gone or useless: start again from a new one.
void BookSynchronizer::reconnect(Reason reason) {
  const bool had_book = state_ == SyncState::Live || state_ == SyncState::Stale;
  discard_book();
  if (had_book) {
    ++stats_.resyncs;
    transition(SyncState::Resyncing, reason);
  }
  if (record_failure()) begin_connect(reason, backoff());
}

/// The connection is healthy but the book is not: rebuild from a snapshot.
void BookSynchronizer::resync(Reason reason) {
  discard_book();
  ++stats_.resyncs;
  if (reason == Reason::SequenceGap) ++stats_.sequence_gaps;
  transition(SyncState::Resyncing, reason);
  if (!record_failure()) return;
  const MonoNs delay = backoff();
  if (delay == 0) {
    begin_buffering(reason);
  } else {
    retry_at_ = now_ + delay;
  }
}

// --- Building a book -------------------------------------------------------

void BookSynchronizer::begin_buffering(Reason reason) {
  discard_book();
  last_data_at_ = now_;
  transition(SyncState::Buffering, reason);
}

void BookSynchronizer::request_snapshot(bool refresh) {
  request_ = Request{next_request_id_++, now_ + config_.snapshot_timeout, refresh};
  if (refresh) last_snapshot_at_ = now_;
  step_.actions.emplace_back(SnapshotAction{request_->id, refresh});
}

/// The snapshot was unusable but the buffered events are still good: keep them
/// and ask again.
void BookSynchronizer::snapshot_problem(Reason reason) {
  if (state_ != SyncState::Buffering) transition(SyncState::Buffering, reason);
  if (!record_failure()) return;
  const MonoNs delay = backoff();
  if (delay == 0) {
    request_snapshot(false);
  } else {
    retry_at_ = now_ + delay;
  }
}

void BookSynchronizer::bridge(const DepthSnapshot& snapshot) {
  transition(SyncState::Syncing, Reason::SnapshotReceived);
  if (snapshot.last_update_id < buffer_.front().first_id) {
    snapshot_problem(Reason::SnapshotTooOld);
    return;
  }
  if (!book_.load_snapshot(snapshot)) {
    snapshot_problem(Reason::SnapshotRejected);
    return;
  }
  last_snapshot_at_ = now_;

  const std::deque<DepthDiff> buffered = std::exchange(buffer_, {});
  for (const DepthDiff& diff : buffered) {
    const auto outcome = book_.apply(diff);
    if (!outcome) {
      resync(reason_for(outcome.error()));
      return;
    }
    if (outcome.value() == ApplyOutcome::Applied) {
      ++stats_.events_applied;
      remember(diff);
    } else {
      ++stats_.events_ignored_old;
    }
  }
  // Without a bridging event yet, stay in SYNCING and wait for the next one.
  if (!history_.empty()) go_live(Reason::Bridged);
}

void BookSynchronizer::go_live(Reason reason) {
  if (reason == Reason::Bridged) live_since_ = now_;
  transition(SyncState::Live, reason);
}

void BookSynchronizer::remember(DepthDiff diff) {
  if (history_.size() >= config_.history) history_.pop_front();
  history_.push_back(std::move(diff));
}

void BookSynchronizer::apply_live(DepthDiff diff) {
  const auto outcome = book_.apply(diff);
  if (!outcome) {
    resync(reason_for(outcome.error()));
    return;
  }
  if (outcome.value() == ApplyOutcome::IgnoredOld) {
    ++stats_.events_ignored_old;
    // Expected right after a snapshot. Once LIVE, repeats are not fresh data
    // and must not hold off the staleness timer.
    if (state_ == SyncState::Syncing) last_data_at_ = now_;
    return;
  }
  ++stats_.events_applied;
  last_data_at_ = now_;
  remember(std::move(diff));
  if (state_ == SyncState::Syncing) {
    go_live(Reason::Bridged);
  } else if (state_ == SyncState::Stale) {
    go_live(Reason::DataResumed);
  }
  if (pending_refresh_) try_finish_refresh();
}

// --- Refreshing a live book ------------------------------------------------

/// A fresh snapshot audits the live book and re-centres its known range.
void BookSynchronizer::maybe_refresh() {
  if (request_ || pending_refresh_) return;
  const MonoNs age = now_ - last_snapshot_at_;
  const auto coverage = book_.coverage_bps();
  const bool thin = coverage && *coverage < config_.min_coverage_bps;
  if (age >= config_.refresh_interval || (thin && age >= config_.min_refresh_spacing)) {
    request_snapshot(true);
  }
}

void BookSynchronizer::refresh_failed() {
  // Not a sync failure: the live book is still contiguous. Try again later.
  pending_refresh_.reset();
  ++stats_.refreshes_failed;
}

void BookSynchronizer::try_finish_refresh() {
  // A snapshot ahead of the stream waits until the live book reaches it.
  if (book_.last_update_id() < pending_refresh_->last_update_id) return;

  OrderBook candidate;
  if (!candidate.load_snapshot(*pending_refresh_)) {
    refresh_failed();
    return;
  }
  // Roll the snapshot forward through the same events the live book has seen.
  for (const DepthDiff& diff : history_) {
    if (!candidate.apply(diff)) {
      refresh_failed();  // the snapshot predates our retained history
      return;
    }
  }
  if (candidate.last_update_id() != book_.last_update_id()) {
    refresh_failed();
    return;
  }

  pending_refresh_.reset();
  if (OrderBook::compare(book_, candidate).mismatched != 0) {
    ++stats_.audit_mismatches;
    resync(Reason::AuditMismatch);
    return;
  }
  book_ = std::move(candidate);
  ++stats_.refreshes_ok;
}

}  // namespace obl
