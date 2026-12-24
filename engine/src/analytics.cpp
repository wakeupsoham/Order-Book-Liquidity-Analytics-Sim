#include "obl/analytics.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace obl {
namespace {

constexpr MonoNs kNsPerMs = 1'000'000;
constexpr MonoNs kNsPerS = 1'000'000'000;

/// Whether a sample on a fixed schedule is due. The schedule does not shift when
/// a tick is late, so jitter cannot accumulate into missing samples.
bool due(std::optional<MonoNs>& next, MonoNs period, MonoNs now) {
  if (!next || now > *next + period) {
    next = now + period;
    return true;
  }
  if (now < *next) return false;
  *next += period;
  return true;
}

bool usable(const Level& level) noexcept {
  return level.price.v > 0 && level.price.v <= kMaxPriceTicks && level.qty.v > 0 &&
         level.qty.v <= kMaxQtyLots;
}

}  // namespace

void validate(const AnalyticsConfig& c) {
  validate(c.metrics);
  validate(c.detector);
  constexpr std::int64_t kMaxWindow = 86'400;
  if (c.windows_s.empty() ||
      std::ranges::any_of(c.windows_s, [](auto w) { return w <= 0 || w > kMaxWindow; }) ||
      c.sample_ms <= 0 || c.return_ms < c.sample_ms || c.rolling_levels == 0 ||
      c.bucket_ticks.empty() || !(c.auto_bucket_bps > 0.0) ||
      std::ranges::any_of(c.bucket_ticks, [](auto w) { return w < 0 || w > kMaxPriceTicks; }) ||
      !(c.concentration_band_bps > 0.0) || !(c.large_trade_multiple > 0.0)) {
    throw std::invalid_argument("AnalyticsConfig: a value is out of range");
  }
}

Analytics::Analytics(AnalyticsConfig config)
    : config_((validate(config), std::move(config))) {
  for (const std::int64_t seconds : config_.windows_s) windows_.emplace_back(seconds * kNsPerS);
  longest_ = static_cast<std::size_t>(std::ranges::max_element(config_.windows_s) -
                                      config_.windows_s.begin());
}

std::int64_t round_step(double x) noexcept {
  std::int64_t best = 1;
  for (std::int64_t power = 1; power <= kMaxPriceTicks / 10; power *= 10) {
    for (const std::int64_t m : {1, 2, 5}) {
      if (static_cast<double>(m * power) <= x) best = m * power;
    }
  }
  return best;
}

void Analytics::create_detectors(double mid) {
  for (std::int64_t width : config_.bucket_ticks) {
    if (width == 0) width = round_step(mid * config_.auto_bucket_bps / 1e4);
    if (std::ranges::none_of(detectors_,
                             [&](const auto& d) { return d.bucket_ticks() == width; })) {
      detectors_.emplace_back(config_.detector, width);
    }
  }
}

void Analytics::on_book_reset(const OrderBook& book, MonoNs now) {
  if (detectors_.empty()) {
    const auto mid = book.mid_ticks();
    if (!mid) return;
    create_detectors(*mid);
  }
  for (LiquidityDetector& d : detectors_) {
    d.advance(now);
    d.reset(book);
  }
  last_mid_.reset();  // a return across the outage would not be a one-step return
}

void Analytics::on_book_lost() {
  for (LiquidityDetector& d : detectors_) d.lose_book();
}

void Analytics::on_book_rebased(const OrderBook& book) {
  for (LiquidityDetector& d : detectors_) d.rebase(book);
}

void Analytics::on_book_change(const OrderBook& book, const std::vector<LevelDelta>& deltas,
                               std::int64_t exchange_ts_us, MonoNs now) {
  const auto mid = book.mid_ticks();
  for (LiquidityDetector& d : detectors_) {
    if (mid) {
      d.on_change(deltas, *mid, exchange_ts_us, now);
    } else {
      d.lose_book();  // without two sides there is no distance from mid
    }
  }
}

void Analytics::on_trade(const Trade& trade, MonoNs now) {
  if (!usable({trade.price, trade.qty})) {
    ++trades_rejected_;
    return;
  }
  // "Large" is judged against trades before this one.
  TradeFlow& history = windows_[longest_].trades;
  history.expire(now);
  const bool large = history.count() >= std::max<std::size_t>(config_.large_trade_min_history, 1) &&
                     static_cast<double>(trade.qty.v) >=
                         config_.large_trade_multiple * history.mean_qty();
  for (Window& w : windows_) w.trades.push(now, trade, large);
  (trade.resting_side() == Side::Ask ? total_buy_ : total_sell_) +=
      static_cast<std::uint64_t>(trade.qty.v);
  for (LiquidityDetector& d : detectors_) d.on_trade(trade);
}

void Analytics::on_quote(const Quote& quote, MonoNs now) {
  if (!quote.bid || !quote.ask || !usable(*quote.bid) || !usable(*quote.ask)) {
    last_quote_.reset();
    return;
  }
  if (last_quote_) {
    const std::int64_t e =
        ofi_contribution(*last_quote_->bid, *last_quote_->ask, *quote.bid, *quote.ask);
    const std::int64_t depth = quote.bid->qty.v + quote.ask->qty.v;
    for (Window& w : windows_) w.ofi.push(now, e, depth);
    total_ofi_ += static_cast<std::uint64_t>(e);  // wraps; only used in the digest
  }
  last_quote_ = quote;
}

std::optional<double> Analytics::mean_hhi(const OrderBook& book) const {
  if (detectors_.empty()) return std::nullopt;
  const PriceTicks width{detectors_.front().bucket_ticks()};
  const auto bid = concentration(book, Side::Bid, width, config_.concentration_band_bps);
  const auto ask = concentration(book, Side::Ask, width, config_.concentration_band_bps);
  if (!bid || !ask) return std::nullopt;
  return (bid->hhi + ask->hhi) / 2.0;
}

void Analytics::on_time(const OrderBook* live, MonoNs now) {
  for (LiquidityDetector& d : detectors_) d.advance(now);
  if (live == nullptr || !live->mid_ticks()) {
    last_mid_.reset();
    next_sample_.reset();
    next_return_.reset();
    return;
  }

  if (due(next_sample_, config_.sample_ms * kNsPerMs, now)) {
    const double spread = *live->spread_bps();
    const auto top = level_imbalance(*live, config_.rolling_levels);
    const auto hhi = mean_hhi(*live);
    for (Window& w : windows_) {
      w.spread.push(now, spread);
      if (top) w.imbalance.push(now, *top);
      if (hhi) w.concentration.push(now, *hhi);
    }
  }
  if (due(next_return_, config_.return_ms * kNsPerMs, now)) {
    const double mid = *live->mid_ticks();
    if (last_mid_) {
      const double r = std::log(mid / *last_mid_) * 1e4;
      for (Window& w : windows_) w.squared_returns.push(now, r * r);
    }
    last_mid_ = mid;
  }
}

AnalyticsSnapshot Analytics::snapshot(const OrderBook* live, MonoNs now) {
  AnalyticsSnapshot out;
  if (live != nullptr) {
    out.book = compute_metrics(*live, config_.metrics);
    if (!detectors_.empty()) {
      const PriceTicks width{detectors_.front().bucket_ticks()};
      const double band = config_.concentration_band_bps;
      out.bid_concentration = concentration(*live, Side::Bid, width, band);
      out.ask_concentration = concentration(*live, Side::Ask, width, band);
    }
  }
  for (std::size_t i = 0; i < windows_.size(); ++i) {
    Window& w = windows_[i];
    w.spread.expire(now);
    w.squared_returns.expire(now);
    w.imbalance.expire(now);
    w.concentration.expire(now);
    w.trades.expire(now);
    w.ofi.expire(now);

    WindowMetrics m;
    m.window_s = config_.windows_s[i];
    m.coverage = std::min(1.0, static_cast<double>(w.spread.count()) *
                                   static_cast<double>(config_.sample_ms) /
                                   (static_cast<double>(m.window_s) * 1e3));
    m.spread_bps_mean = w.spread.mean();
    m.spread_bps_stddev = w.spread.stddev();
    if (w.squared_returns.count() > 0) {
      m.realized_vol_bps = std::sqrt(std::max(0.0, w.squared_returns.sum()));
    }
    m.imbalance_mean = w.imbalance.mean();
    m.imbalance_stddev = w.imbalance.stddev();
    m.concentration_mean = w.concentration.mean();
    m.trades = w.trades.stats();
    m.ofi = w.ofi.stats();
    out.windows.push_back(m);
  }
  for (const LiquidityDetector& d : detectors_) {
    out.detectors.push_back(
        {d.bucket_ticks(), d.significant_qty(), d.large_qty(), d.walls(), d.stats()});
  }
  return out;
}

std::vector<LiquidityEvent> Analytics::take_events() {
  std::vector<LiquidityEvent> out;
  for (LiquidityDetector& d : detectors_) {
    const std::vector<LiquidityEvent> events = d.take_events();
    out.insert(out.end(), events.begin(), events.end());
  }
  std::ranges::stable_sort(out, {}, &LiquidityEvent::at_us);
  return out;
}

std::uint64_t Analytics::digest() const noexcept {
  std::uint64_t hash = 0xcbf29ce484222325ULL;
  const auto add = [&hash](std::uint64_t value) {
    hash = (hash ^ value) * 0x100000001b3ULL;
    hash ^= hash >> 32;
  };
  for (const LiquidityDetector& d : detectors_) add(d.digest());
  for (const std::uint64_t value : {total_buy_, total_sell_, total_ofi_, trades_rejected_}) {
    add(value);
  }
  return hash;
}

}  // namespace obl
