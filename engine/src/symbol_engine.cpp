#include "obl/symbol_engine.hpp"

#include <algorithm>
#include <utility>

namespace obl {
namespace {

/// What an event will change, given the book before it. If a price repeats, only
/// its last entry counts, as in OrderBook::apply().
void collect_deltas(const OrderBook& book, Side side, std::vector<Level> levels,
                    std::vector<LevelDelta>& out) {
  std::ranges::stable_sort(levels, {}, &Level::price);
  for (std::size_t i = 0; i < levels.size(); ++i) {
    if (i + 1 < levels.size() && levels[i + 1].price == levels[i].price) continue;
    const std::int64_t delta = levels[i].qty.v - book.quantity_at(side, levels[i].price).v;
    if (delta != 0) out.push_back({side, levels[i].price, delta});
  }
}

}  // namespace

SymbolEngine::SymbolEngine(SyncConfig sync, AnalyticsConfig analytics,
                           std::optional<HeatmapConfig> heatmap)
    : sync_(sync), analytics_(std::move(analytics)) {
  if (heatmap) heatmap_.emplace(*heatmap);
}

/// Until this input arrived the book was as it stands, so columns that ended
/// before it are finished first.
void SymbolEngine::advance_clock(MonoNs now) {
  now_ = std::max(now_, now);
  if (heatmap_) heatmap_->advance(now_);
}

/// Tell the analytics what a synchronizer step meant for the book.
Step SymbolEngine::after(Step step) {
  bool replaced = false;
  for (const Transition& t : step.transitions) {
    if (t.to == SyncState::Live && t.reason == Reason::Bridged) {
      analytics_.on_book_reset(*sync_.last_known_book(), now_);
      replaced = true;
    } else if (t.from == SyncState::Live || t.from == SyncState::Stale) {
      if (t.to != SyncState::Live && t.to != SyncState::Stale) analytics_.on_book_lost();
    }
  }
  const std::uint64_t refreshes = sync_.stats().refreshes_ok;
  if (refreshes != refreshes_seen_) {
    refreshes_seen_ = refreshes;
    analytics_.on_book_rebased(*sync_.last_known_book());
    replaced = true;
  }
  if (heatmap_) heatmap_->on_state(sync_.live_book(), replaced, now_);
  return step;
}

Step SymbolEngine::start(MonoNs now) {
  advance_clock(now);
  return after(sync_.start(now_));
}

Step SymbolEngine::on_connected(std::uint64_t conn_id, MonoNs now) {
  advance_clock(now);
  analytics_.on_feed_restarted();
  return after(sync_.on_connected(conn_id, now_));
}

Step SymbolEngine::on_disconnected(std::uint64_t conn_id, MonoNs now) {
  advance_clock(now);
  return after(sync_.on_disconnected(conn_id, now_));
}

Step SymbolEngine::on_depth(DepthDiff diff, MonoNs now) {
  advance_clock(now);
  const OrderBook* book = sync_.last_known_book();
  std::vector<LevelDelta> deltas;
  const std::uint64_t applied = sync_.stats().events_applied;
  const auto timestamp = diff.exchange_ts_us;
  if (book != nullptr) {
    collect_deltas(*book, Side::Bid, diff.bids, deltas);
    collect_deltas(*book, Side::Ask, diff.asks, deltas);
  }
  Step step = sync_.on_depth(std::move(diff), now_);
  // Report the change before after() can report a refresh that includes it.
  if (book != nullptr && sync_.last_known_book() != nullptr &&
      sync_.stats().events_applied == applied + 1) {
    if (heatmap_) heatmap_->on_change(*sync_.last_known_book(), deltas, now_);
    if (timestamp) {
      analytics_.on_book_change(*sync_.last_known_book(), deltas, *timestamp, now_);
    } else {
      analytics_.on_book_lost();  // cannot be matched with trades
    }
  }
  return after(std::move(step));
}

Step SymbolEngine::on_depth_rejected(MonoNs now) {
  advance_clock(now);
  return after(sync_.on_depth_rejected(now_));
}

Step SymbolEngine::on_snapshot(std::uint64_t request_id, DepthSnapshot snapshot, MonoNs now) {
  advance_clock(now);
  return after(sync_.on_snapshot(request_id, std::move(snapshot), now_));
}

Step SymbolEngine::on_snapshot_failed(std::uint64_t request_id, MonoNs now) {
  advance_clock(now);
  return after(sync_.on_snapshot_failed(request_id, now_));
}

Step SymbolEngine::on_tick(MonoNs now) {
  advance_clock(now);
  Step step = after(sync_.on_tick(now_));
  analytics_.on_time(sync_.live_book(), now_);
  return step;
}

void SymbolEngine::on_trade(const Trade& trade, MonoNs now) {
  advance_clock(now);
  analytics_.on_trade(trade, now_);
}

void SymbolEngine::on_quote(const Quote& quote, MonoNs now) {
  advance_clock(now);
  analytics_.on_quote(quote, now_);
}

}  // namespace obl
