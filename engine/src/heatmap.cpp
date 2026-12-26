#include "obl/heatmap.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <utility>

#include "obl/metrics.hpp"

namespace obl {
namespace {
constexpr MonoNs kNsPerMs = 1'000'000;
}

void validate(const HeatmapConfig& c) {
  if (c.column_ms < 10 || c.column_ms > 60'000 || !(c.bin_bps > 0.0) || !(c.band_bps > 0.0) ||
      !(c.band_bps < 10'000.0) || !(c.band_bps / c.bin_bps <= 5'000.0)) {
    throw std::invalid_argument("HeatmapConfig: a value is out of range");
  }
}

HeatmapSampler::HeatmapSampler(HeatmapConfig config) : config_(config) { validate(config_); }

void HeatmapSampler::advance(MonoNs now) {
  while (active_ && now >= next_end_) {
    const MonoNs end = next_end_;
    close(end);
    start_ = end;
    next_end_ = end + config_.column_ms * kNsPerMs;
  }
}

void HeatmapSampler::on_change(const OrderBook& book, const std::vector<LevelDelta>& deltas,
                               MonoNs now) {
  if (!active_) return;  // on_state() will read the whole book
  // Summed per bin first: size moving between two levels of one bin must not
  // look like a moment when both held it.
  std::map<std::pair<Side, std::int64_t>, std::int64_t> bins;
  for (const LevelDelta& d : deltas) bins[{d.side, bin_of(d.price)}] += d.delta;
  for (const auto& [key, delta] : bins) {
    Cells& cells = key.first == Side::Bid ? bids_ : asks_;
    Cell& cell = cells.try_emplace(key.second, Cell{0, 0, 0.0, start_}).first->second;
    settle(cell, now);
    cell.qty += delta;
    // At the very start of a column the old size was never displayed in it.
    cell.peak = now == start_ ? cell.qty : std::max(cell.peak, cell.qty);
  }
  note_touch(book);
}

void HeatmapSampler::on_state(const OrderBook* live, bool replaced, MonoNs now) {
  const bool usable = live != nullptr && live->mid_ticks().has_value();
  if (active_ && (!usable || replaced)) {
    close(now);
    active_ = false;
  }
  if (usable && !active_) rebuild(*live, now);
}

std::vector<HeatmapColumn> HeatmapSampler::take_columns() { return std::exchange(done_, {}); }

void HeatmapSampler::rebuild(const OrderBook& book, MonoNs now) {
  if (width_ == 0) width_ = round_step(*book.mid_ticks() * config_.bin_bps / 1e4);
  const MonoNs period = config_.column_ms * kNsPerMs;
  active_ = true;
  start_ = now;
  next_end_ = (now / period + 1) * period;
  bids_.clear();
  asks_.clear();
  const auto fill = [&](Cells& cells, const auto& levels) {
    for (const auto& [price, qty] : levels) {
      Cell& cell = cells.try_emplace(bin_of(price), Cell{0, 0, 0.0, now}).first->second;
      cell.qty += qty.v;
      cell.peak = cell.qty;
    }
  };
  fill(bids_, book.bids());
  fill(asks_, book.asks());
  known_ = book.known_range();
  note_touch(book);
}

void HeatmapSampler::note_touch(const OrderBook& book) {
  // A one-sided book cannot be placed on the price axis; keep the last touch.
  if (const auto bid = book.best_bid()) best_bid_ = bid->price;
  if (const auto ask = book.best_ask()) best_ask_ = ask->price;
}

/// Bring a cell up to `until`. Cells untouched since an earlier column start
/// afresh at this column's start, so closing a column need not visit them.
void HeatmapSampler::settle(Cell& cell, MonoNs until) const noexcept {
  if (cell.since < start_) {
    cell.since = start_;
    cell.area = 0.0;
    cell.peak = cell.qty;
  }
  cell.area += static_cast<double>(cell.qty) * static_cast<double>(until - cell.since);
  cell.since = until;
}

void HeatmapSampler::close(MonoNs end) {
  if (end <= start_) return;
  const double mid = (static_cast<double>(best_bid_.v) + static_cast<double>(best_ask_.v)) / 2.0;
  const std::int64_t low = band_limit(Side::Bid, mid, config_.band_bps).v / width_;
  const std::int64_t high = band_limit(Side::Ask, mid, config_.band_bps).v / width_;
  HeatmapColumn column;
  column.index = next_index_++;
  column.start = start_;
  column.end = end;
  column.bin_ticks = width_;
  column.best_bid = best_bid_;
  column.best_ask = best_ask_;
  column.bids = extract(bids_, Side::Bid, low, high, end);
  column.asks = extract(asks_, Side::Ask, low, high, end);
  done_.push_back(std::move(column));
}

HeatmapSide HeatmapSampler::extract(Cells& cells, Side side, std::int64_t low, std::int64_t high,
                                    MonoNs end) const {
  constexpr float kUnknown = std::numeric_limits<float>::quiet_NaN();
  HeatmapSide out;
  std::vector<std::pair<std::int64_t, Cell>> used;
  for (auto it = cells.lower_bound(low); it != cells.end() && it->first <= high; ++it) {
    Cell& cell = it->second;
    settle(cell, end);
    if (cell.peak > 0) used.emplace_back(it->first, cell);
    cell.area = 0.0;  // the next column starts here
    cell.peak = cell.qty;
  }
  std::erase_if(cells, [](const auto& entry) { return entry.second.qty == 0; });
  // Each side covers the band from its far edge to its nearest used bin, so the
  // other side's empty half is not sent.
  if (used.empty()) return out;
  const std::int64_t first = side == Side::Bid ? low : used.front().first;
  const std::int64_t last = side == Side::Bid ? used.back().first : high;
  const auto rows = static_cast<std::size_t>(last - first + 1);
  out.first_bin = first;
  out.average.assign(rows, 0.0F);
  out.peak.assign(rows, 0.0F);
  for (const auto& [bin, cell] : used) {
    const auto row = static_cast<std::size_t>(bin - first);
    out.average[row] = static_cast<float>(cell.area / static_cast<double>(end - start_));
    out.peak[row] = static_cast<float>(cell.peak);
  }
  for (std::size_t row = 0; row < rows; ++row) {
    const std::int64_t bin = first + static_cast<std::int64_t>(row);
    if (!known_.contains(PriceTicks{bin * width_}) ||
        !known_.contains(PriceTicks{(bin + 1) * width_ - 1})) {
      out.average[row] = kUnknown;
      out.peak[row] = kUnknown;
    }
  }
  return out;
}

}  // namespace obl
