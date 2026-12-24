#include "obl/detector.hpp"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <stdexcept>

#include "obl/metrics.hpp"

namespace obl {
namespace {

constexpr std::int64_t kMsToUs = 1'000;
constexpr std::int64_t kSecondUs = 1'000'000;
constexpr std::int64_t kFlowWindowUs = 300 * kSecondUs;
constexpr std::size_t kMaxPendingTrades = 200'000;

double clamp01(double x) noexcept { return std::clamp(x, 0.0, 1.0); }

template <class T, class Older>
void drop_front_while(std::deque<T>& items, Older older) {
  while (!items.empty() && older(items.front())) items.pop_front();
}

}  // namespace

std::string_view to_string(EventType type) noexcept {
  switch (type) {
    case EventType::LargeWall: return "LARGE_WALL";
    case EventType::WallEnded: return "WALL_ENDED";
    case EventType::LiquidityAddition: return "LIQUIDITY_ADDITION";
    case EventType::LiquidityWithdrawal: return "LIQUIDITY_WITHDRAWAL";
    case EventType::PossibleMigration: return "POSSIBLE_MIGRATION";
    case EventType::PotentialSpoofingLikePattern: return "POTENTIAL_SPOOFING_LIKE_PATTERN";
    case EventType::LiquidityAbsorption: return "LIQUIDITY_ABSORPTION";
  }
  return "UNKNOWN";
}

std::string_view to_string(Cause cause) noexcept {
  switch (cause) {
    case Cause::None: return "NONE";
    case Cause::LikelyConsumed: return "LIKELY_CONSUMED";
    case Cause::LikelyCancelled: return "LIKELY_CANCELLED";
    case Cause::Mixed: return "MIXED";
    case Cause::LeftBand: return "LEFT_BAND";
    case Cause::BookLost: return "BOOK_LOST";
  }
  return "UNKNOWN";
}

void validate(const DetectorConfig& c) {
  const auto positive = [](double x) { return std::isfinite(x) && x > 0.0; };
  const auto share = [](double x) { return x >= 0.0 && x <= 1.0; };
  const bool ok =
      positive(c.band_bps) && c.band_bps < 10'000.0 && c.holdback_ms >= 0 && c.baseline_s > 0 &&
      c.warmup_s > 0 && c.warmup_s <= c.baseline_s && share(c.significant_quantile) &&
      share(c.large_quantile) && c.significant_quantile <= c.large_quantile && c.min_qty >= 0 &&
      c.local_ratio >= 0.0 && std::isfinite(c.local_ratio) && c.wall_persistence_ms >= 0 &&
      share(c.wall_exit_ratio) && share(c.consumed_ratio) && share(c.cancelled_ratio) &&
      c.cancelled_ratio <= c.consumed_ratio && c.migration_window_ms >= 0 &&
      positive(c.migration_distance_bps) && share(c.migration_similarity) &&
      c.migration_baseline_ms > c.migration_window_ms && share(c.migration_min_score) &&
      c.spoof_max_life_ms > 0 && share(c.spoof_max_executed) && c.spoof_max_mid_move_bps >= 0.0 &&
      positive(c.spoof_zone_bps) && c.spoof_lookback_ms > 0 && c.spoof_min_repeats > 0 &&
      c.spoof_min_excess >= 0.0 && std::isfinite(c.spoof_min_excess) &&
      c.spoof_cooldown_ms >= 0 && positive(c.absorption_volume_ratio) &&
      c.absorption_retained >= 0.0 && share(c.absorption_flow_share) && c.absorption_gap_ms > 0 &&
      c.absorption_window_ms > 0;
  if (!ok) throw std::invalid_argument("DetectorConfig: a value is out of range");
}

LiquidityDetector::LiquidityDetector(DetectorConfig config, std::int64_t bucket_ticks)
    : config_(config), width_(bucket_ticks), sizes_(config.baseline_s) {
  validate(config_);
  if (width_ < 1 || width_ > kMaxPriceTicks) {
    throw std::invalid_argument("LiquidityDetector: bucket width is out of range");
  }
}

// --- Book lifecycle --------------------------------------------------------

void LiquidityDetector::rebuild_view(const OrderBook& book) {
  view_.clear();
  for (const auto& [price, qty] : book.bids()) {
    view_[{Side::Bid, bucket_of(Side::Bid, price, width_)}] += qty.v;
  }
  for (const auto& [price, qty] : book.asks()) {
    view_[{Side::Ask, bucket_of(Side::Ask, price, width_)}] += qty.v;
  }
}

void LiquidityDetector::reset(const OrderBook& book) {
  if (active_) lose_book();
  const auto mid = book.mid_ticks();
  if (!mid) return;  // a one-sided book has no band; wait for the next reset
  mid_ = *mid;
  rebuild_view(book);
  active_ = true;
}

void LiquidityDetector::lose_book() {
  if (!active_) return;
  // What was already received was still a correct book, so finish it first.
  while (!pending_.empty()) {
    finish(pending_.front());
    pending_.pop_front();
  }
  while (!tracks_.empty()) {
    const auto it = tracks_.begin();
    const auto level = view_.find(it->first);
    close_track(it, Cause::BookLost, level == view_.end() ? 0 : level->second);
  }
  gone_.clear();
  arrived_.clear();
  gone_history_.clear();
  arrived_history_.clear();
  history_since_us_.reset();
  absorptions_.clear();
  trades_.clear();
  view_.clear();
  last_sample_us_.reset();
  active_ = false;
}

void LiquidityDetector::rebase(const OrderBook& book) {
  if (!active_) return;
  // The view runs behind the book, so take the pending changes back out.
  rebuild_view(book);
  for (const Pending& change : pending_) {
    for (const auto& [key, delta] : change.deltas) {
      if ((view_[key] -= delta) == 0) view_.erase(key);
    }
  }
}

// --- Inputs ----------------------------------------------------------------

void LiquidityDetector::on_change(const std::vector<LevelDelta>& deltas, double mid,
                                  std::int64_t exchange_ts_us, MonoNs now) {
  if (!active_) return;
  Pending change{{}, mid, exchange_ts_us, now + config_.holdback_ms * 1'000'000};
  change.deltas.reserve(deltas.size());
  for (const LevelDelta& d : deltas) {
    change.deltas.push_back({{d.side, bucket_of(d.side, d.price, width_)}, d.delta});
  }
  pending_.push_back(std::move(change));
}

void LiquidityDetector::on_trade(const Trade& trade) {
  if (!active_) return;
  if (now_us_ != 0 && trade.trade_ts_us <= now_us_) ++stats_.trades_late;
  if (trades_.size() >= kMaxPendingTrades) trades_.pop_front();
  const Side side = trade.resting_side();
  trades_.push_back({{side, bucket_of(side, trade.price, width_)}, trade.qty.v, trade.trade_ts_us});
}

void LiquidityDetector::advance(MonoNs now) {
  while (!pending_.empty() && pending_.front().due <= now) {
    finish(pending_.front());
    pending_.pop_front();
  }
}

std::vector<LiquidityEvent> LiquidityDetector::take_events() { return std::exchange(events_, {}); }

std::vector<Wall> LiquidityDetector::walls() const {
  std::vector<Wall> out;
  for (const auto& [key, track] : tracks_) {
    if (!track.announced) continue;
    out.push_back({width_, key.side, key.price, bucket_qty(key.side, key.price),
                   QtyLots{track.peak}, QtyLots{track.executed}, track.opened_us});
  }
  return out;
}

QtyLots LiquidityDetector::bucket_qty(Side side, PriceTicks bucket) const {
  const auto it = view_.find({side, bucket});
  return QtyLots{it == view_.end() ? 0 : it->second};
}

std::optional<QtyLots> LiquidityDetector::significant_qty() const noexcept {
  if (!warm()) return std::nullopt;
  return QtyLots{significant_};
}

std::optional<QtyLots> LiquidityDetector::large_qty() const noexcept {
  if (!warm()) return std::nullopt;
  return QtyLots{large_};
}

// --- One finished depth interval -------------------------------------------

void LiquidityDetector::finish(const Pending& change) {
  ++stats_.changes;
  now_us_ = change.at_us;
  mid_ = change.mid;

  std::map<Key, Flow> flows;
  for (const auto& [key, delta] : change.deltas) flows[key].delta += delta;
  std::erase_if(trades_, [&](const PendingTrade& t) {
    if (t.at_us > now_us_) return false;
    flows[t.key].executed += t.qty;
    recent_flow_.push_back({t.key, t.qty, now_us_});
    flow_volume_[static_cast<std::size_t>(t.key.side)] += t.qty;
    ++stats_.trades_matched;
    return true;
  });
  drop_front_while(recent_flow_, [&](const PendingTrade& t) {
    if (t.at_us > now_us_ - kFlowWindowUs) return false;
    flow_volume_[static_cast<std::size_t>(t.key.side)] -= t.qty;
    return true;
  });
  const std::int64_t migration_start = now_us_ - config_.migration_window_ms * kMsToUs;
  const auto expired = [&](const Movement& m) { return m.at_us < migration_start; };
  drop_front_while(gone_, expired);
  drop_front_while(arrived_, expired);
  const std::int64_t baseline_start = now_us_ - config_.migration_baseline_ms * kMsToUs;
  const auto too_old = [&](const Movement& m) { return m.at_us < baseline_start; };
  drop_front_while(gone_history_, too_old);
  drop_front_while(arrived_history_, too_old);
  if (!history_since_us_) history_since_us_ = now_us_;

  for (const auto& [key, flow] : flows) apply_flow(key, flow);
  // Only now, because whether a bucket stands out depends on its neighbours.
  for (const auto& [key, flow] : flows) {
    if (!warm() || flow.delta <= 0 || !in_band(key)) continue;
    const std::int64_t qty = bucket_qty(key.side, key.price).v;
    // Size that mostly arrived in this one change was seen appearing.
    maybe_open_track(key, qty, flow.delta >= qty - flow.delta);
  }
  announce_and_prune_tracks();
  if (!last_sample_us_ || now_us_ - *last_sample_us_ >= kSecondUs) once_per_second();
}

void LiquidityDetector::apply_flow(const Key& key, const Flow& flow) {
  const auto it = view_.try_emplace(key, 0).first;
  const std::int64_t before = it->second;
  std::int64_t after = before + flow.delta;
  if (after < 0) {
    ++stats_.view_errors;
    after = 0;
  }
  if (after == 0) {
    view_.erase(it);
  } else {
    it->second = after;
  }

  update_track(key, flow, after);
  if (!warm() || !in_band(key)) return;
  report_change(key, flow, after);
  if (flow.executed > 0) update_absorption(key, flow, before, after);
}

/// Additions and withdrawals, and the pairs of them that may be one movement.
void LiquidityDetector::report_change(const Key& key, const Flow& flow, std::int64_t after) {
  // Trades reduce displayed size, so what was added or withdrawn is the change
  // beyond them. A level that traded 5 and fell by 2 had 3 added.
  const std::int64_t net = flow.delta + flow.executed;
  if (flow.delta > 0 && net >= significant_) {
    LiquidityEvent e;
    e.type = EventType::LiquidityAddition;
    e.side = key.side;
    e.price = key.price;
    e.qty = QtyLots{net};
    e.remaining = QtyLots{after};
    e.executed = QtyLots{flow.executed};
    e.threshold = QtyLots{significant_};
    emit(e);
    match_migration({key, net, now_us_}, true);
  }

  const std::int64_t reduction = -flow.delta;
  if (reduction < significant_) return;
  const std::int64_t traded = std::min(flow.executed, reduction);
  LiquidityEvent e;
  e.type = EventType::LiquidityWithdrawal;
  e.side = key.side;
  e.price = key.price;
  e.qty = QtyLots{reduction};
  e.remaining = QtyLots{after};
  e.executed = QtyLots{traded};
  e.threshold = QtyLots{significant_};
  e.cause = cause_of(traded, reduction);
  e.emptied = after == 0;
  emit(e);
  if (reduction - traded >= significant_) {
    match_migration({key, reduction - traded, now_us_}, false);
  }
}

/// How many matches at least this good a window would contain by coincidence,
/// judging by the time before it. In a busy book most sizes find a partner.
double LiquidityDetector::expected_matches(const std::deque<Movement>& history,
                                           const Movement& moved, double similarity,
                                           double distance) const {
  const std::int64_t window = config_.migration_window_ms * kMsToUs;
  std::int64_t found = 0;
  for (const Movement& m : history) {
    if (m.at_us >= now_us_ - window) break;
    if (m.key.side != moved.key.side || m.key.price == moved.key.price ||
        distance_bps(m.key.price, moved.key.price) > distance) {
      continue;
    }
    const double ratio = static_cast<double>(std::min(m.qty, moved.qty)) /
                         static_cast<double>(std::max(m.qty, moved.qty));
    if (ratio >= similarity) ++found;
  }
  return static_cast<double>(found) * static_cast<double>(window) /
         static_cast<double>(config_.migration_baseline_ms * kMsToUs - window);
}

/// Pair a movement with the most similar recent one in the other direction. Each
/// can explain only one migration, so a match uses both up.
void LiquidityDetector::match_migration(const Movement& moved, bool appeared) {
  (appeared ? arrived_history_ : gone_history_).push_back(moved);
  std::deque<Movement>& others = appeared ? gone_ : arrived_;
  auto best = others.end();
  double similarity = config_.migration_similarity;
  for (auto it = others.begin(); it != others.end(); ++it) {
    if (it->key.side != moved.key.side || it->key.price == moved.key.price ||
        distance_bps(it->key.price, moved.key.price) > config_.migration_distance_bps) {
      continue;
    }
    const double ratio = static_cast<double>(std::min(it->qty, moved.qty)) /
                         static_cast<double>(std::max(it->qty, moved.qty));
    if (ratio >= similarity) {
      similarity = ratio;
      best = it;
    }
  }
  if (best == others.end()) {
    (appeared ? arrived_ : gone_).push_back(moved);
    return;
  }

  const Movement partner = *best;
  others.erase(best);
  if (now_us_ - history_since_us_.value_or(now_us_) < config_.migration_baseline_ms * kMsToUs) {
    return;  // cannot tell yet whether such a match is remarkable
  }
  // Either half may be the commonplace one, so ask from both sides.
  const double distance = distance_bps(partner.key.price, moved.key.price);
  const double score = std::exp(-std::max(
      expected_matches(appeared ? gone_history_ : arrived_history_, moved, similarity, distance),
      expected_matches(appeared ? arrived_history_ : gone_history_, partner, similarity,
                       distance)));
  if (score < config_.migration_min_score) return;
  const Movement& gone = appeared ? partner : moved;
  const Movement& arrived = appeared ? moved : partner;
  LiquidityEvent e;
  e.type = EventType::PossibleMigration;
  e.side = gone.key.side;
  e.price = gone.key.price;
  e.to_price = arrived.key.price;
  e.qty = QtyLots{std::min(gone.qty, arrived.qty)};
  e.threshold = QtyLots{significant_};
  e.duration_us = arrived.at_us - gone.at_us;  // negative if it appeared first
  e.score = score;
  emit(e);
}

// --- Large liquidity -------------------------------------------------------

/// Whether a bucket is large relative to its neighbours, not just to history.
bool LiquidityDetector::stands_out(const Key& key, std::int64_t qty) const {
  std::vector<std::int64_t> near;
  const auto self = view_.find(key);
  if (self == view_.end()) return false;
  for (auto it = self; it != view_.begin() && near.size() < config_.local_neighbours;) {
    --it;
    if (it->first.side != key.side) break;
    near.push_back(it->second);
  }
  const std::size_t below = near.size();
  for (auto it = std::next(self); it != view_.end() && it->first.side == key.side &&
                                  near.size() - below < config_.local_neighbours;
       ++it) {
    near.push_back(it->second);
  }
  if (near.empty()) return true;
  const auto middle = near.begin() + static_cast<std::ptrdiff_t>(near.size() / 2);
  std::nth_element(near.begin(), middle, near.end());
  return static_cast<double>(qty) >= config_.local_ratio * static_cast<double>(*middle);
}

void LiquidityDetector::maybe_open_track(const Key& key, std::int64_t qty, bool appeared) {
  if (qty < large_ || tracks_.contains(key) || !stands_out(key, qty)) return;
  tracks_.emplace(key, Track{now_us_, mid_, appeared, qty, large_});
}

void LiquidityDetector::update_track(const Key& key, const Flow& flow, std::int64_t after) {
  const auto it = tracks_.find(key);
  if (it == tracks_.end()) return;
  Track& track = it->second;
  track.executed += flow.executed;
  track.withdrawn += std::max<std::int64_t>(0, -(flow.delta + flow.executed));
  track.peak = std::max(track.peak, after);
  if (static_cast<double>(after) >= config_.wall_exit_ratio * static_cast<double>(track.peak)) {
    return;
  }
  const std::int64_t outflow = track.executed + track.withdrawn;
  const double executed_share =
      outflow == 0 ? 0.0 : static_cast<double>(track.executed) / static_cast<double>(outflow);
  consider_spoofing(key, track, executed_share);
  close_track(it, cause_of(track.executed, outflow), after);
}

void LiquidityDetector::close_track(std::map<Key, Track>::iterator it, Cause cause,
                                    std::int64_t remaining) {
  const auto [key, track] = *it;
  tracks_.erase(it);
  if (!track.announced) return;  // nobody was told it began
  LiquidityEvent e;
  e.type = EventType::WallEnded;
  e.side = key.side;
  e.price = key.price;
  e.qty = QtyLots{track.peak};
  e.remaining = QtyLots{remaining};
  e.executed = QtyLots{track.executed};
  e.threshold = QtyLots{track.threshold};
  e.cause = cause;
  e.emptied = remaining == 0 && cause != Cause::BookLost && cause != Cause::LeftBand;
  e.duration_us = now_us_ - track.opened_us;
  emit(e);
}

void LiquidityDetector::announce_and_prune_tracks() {
  for (auto it = tracks_.begin(); it != tracks_.end();) {
    const auto current = it++;
    const auto& key = current->first;
    Track& track = current->second;
    const auto level = view_.find(key);
    const std::int64_t qty = level == view_.end() ? 0 : level->second;
    if (!in_band(key)) {
      close_track(current, Cause::LeftBand, qty);
      continue;
    }
    if (track.announced || now_us_ - track.opened_us < config_.wall_persistence_ms * kMsToUs) {
      continue;
    }
    track.announced = true;
    LiquidityEvent e;
    e.type = EventType::LargeWall;
    e.side = key.side;
    e.price = key.price;
    e.qty = QtyLots{qty};
    e.remaining = QtyLots{qty};
    e.executed = QtyLots{track.executed};
    e.threshold = QtyLots{track.threshold};
    e.duration_us = now_us_ - track.opened_us;
    emit(e);
  }
}

/// Large size that appeared, stayed briefly and left without trading, several
/// times in the same area. Ordinary market making can look exactly like this.
void LiquidityDetector::consider_spoofing(const Key& key, const Track& track,
                                          double executed_share) {
  const std::int64_t life = now_us_ - track.opened_us;
  const std::int64_t max_life = config_.spoof_max_life_ms * kMsToUs;
  if (!track.appeared || life > max_life || executed_share > config_.spoof_max_executed) return;
  // Quotes that follow a moving price are repricing, not flickering.
  if (std::abs(mid_ - track.opened_mid) / track.opened_mid * 1e4 >
      config_.spoof_max_mid_move_bps) {
    return;
  }

  drop_front_while(short_lived_, [&](const ShortLived& s) {
    return s.closed_us < now_us_ - config_.spoof_lookback_ms * kMsToUs;
  });
  short_lived_.push_back({key, now_us_});
  const auto near = [&](const Key& other) {
    return other.side == key.side && distance_bps(other.price, key.price) <= config_.spoof_zone_bps;
  };
  const auto repeats = static_cast<std::uint32_t>(
      std::ranges::count_if(short_lived_, [&](const ShortLived& s) { return near(s.key); }));
  if (repeats < config_.spoof_min_repeats) return;
  // On some symbols brief large quotes are routine. What would be unusual is a
  // cluster, so compare with the same number spread evenly over the band.
  const auto on_side = std::ranges::count_if(
      short_lived_, [&](const ShortLived& s) { return s.key.side == key.side; });
  const double expected =
      static_cast<double>(on_side) * band_share(key, config_.spoof_zone_bps);
  if (static_cast<double>(repeats) < config_.spoof_min_excess * expected) return;

  drop_front_while(spoof_reported_, [&](const auto& r) {
    return r.second < now_us_ - config_.spoof_cooldown_ms * kMsToUs;
  });
  if (std::ranges::any_of(spoof_reported_, [&](const auto& r) { return near(r.first); })) return;
  spoof_reported_.push_back({key, now_us_});

  const double size =
      clamp01(static_cast<double>(track.peak) / static_cast<double>(track.threshold) - 1.0);
  const double brevity = 1.0 - static_cast<double>(life) / static_cast<double>(max_life);
  const double unexecuted = config_.spoof_max_executed > 0.0
                                ? 1.0 - executed_share / config_.spoof_max_executed
                                : 1.0;
  const double repetition = clamp01(1.0 - expected / static_cast<double>(repeats));
  LiquidityEvent e;
  e.type = EventType::PotentialSpoofingLikePattern;
  e.side = key.side;
  e.price = key.price;
  e.qty = QtyLots{track.peak};
  e.executed = QtyLots{track.executed};
  e.threshold = QtyLots{track.threshold};
  e.duration_us = life;
  e.count = repeats;
  e.score = (size + brevity + unexecuted + repetition) / 4.0;
  emit(e);
}

// --- Absorption ------------------------------------------------------------

void LiquidityDetector::update_absorption(const Key& key, const Flow& flow, std::int64_t before,
                                          std::int64_t after) {
  const auto it = absorptions_.try_emplace(key, Absorption{now_us_, now_us_, before}).first;
  Absorption& a = it->second;
  // Idle episodes are also dropped once a second, which only frees memory.
  if (now_us_ - a.last_us > config_.absorption_gap_ms * kMsToUs ||
      now_us_ - a.started_us > config_.absorption_window_ms * kMsToUs) {
    a = Absorption{now_us_, now_us_, before};
  }
  a.last_us = now_us_;
  a.executed += flow.executed;

  const auto executed = static_cast<double>(a.executed);
  const auto start = static_cast<double>(a.start_qty);
  const auto side_volume = static_cast<double>(flow_volume_[static_cast<std::size_t>(key.side)]);
  // Without a normal amount displayed at the start, "it held" means nothing.
  if (a.reported || a.start_qty < std::max<std::int64_t>(typical_, 1) ||
      executed < config_.absorption_volume_ratio * start ||
      executed < config_.absorption_flow_share * side_volume ||
      static_cast<double>(after) < config_.absorption_retained * start) {
    return;
  }
  a.reported = true;
  LiquidityEvent e;
  e.type = EventType::LiquidityAbsorption;
  e.side = key.side;
  e.price = key.price;
  e.qty = QtyLots{a.start_qty};
  e.remaining = QtyLots{after};
  e.executed = QtyLots{a.executed};
  e.threshold = QtyLots{typical_};
  e.duration_us = now_us_ - a.started_us;
  e.score = clamp01(executed / start / (4.0 * config_.absorption_volume_ratio));
  emit(e);
}

// --- Baselines -------------------------------------------------------------

void LiquidityDetector::once_per_second() {
  last_sample_us_ = now_us_;
  std::vector<std::int64_t> sizes;
  for (const auto& [key, qty] : view_) {
    if (in_band(key)) sizes.push_back(qty);
  }
  // Compare against history that does not yet include this moment.
  if (sizes_.slots() >= config_.warmup_s) {
    const std::int64_t floor = std::max<std::int64_t>(config_.min_qty, 1);
    significant_ = std::max(floor, sizes_.quantile(config_.significant_quantile).value_or(floor));
    large_ = std::max(floor, sizes_.quantile(config_.large_quantile).value_or(floor));
    typical_ = sizes_.quantile(0.5).value_or(1);
    for (const auto& [key, qty] : view_) {
      if (in_band(key)) maybe_open_track(key, qty, false);
    }
  }
  sizes_.push(sizes);
  std::erase_if(absorptions_, [&](const auto& entry) {
    return now_us_ - entry.second.last_us > config_.absorption_gap_ms * kMsToUs;
  });
}

// --- Helpers ---------------------------------------------------------------

bool LiquidityDetector::in_band(const Key& key) const noexcept {
  return std::abs(static_cast<double>(key.price.v) - mid_) <= mid_ * config_.band_bps / 1e4;
}

/// Share of one side's band that lies within `radius_bps` of a bucket.
double LiquidityDetector::band_share(const Key& key, double radius_bps) const noexcept {
  const double depth = std::abs(static_cast<double>(key.price.v) - mid_) / mid_ * 1e4;
  const double from = std::max(0.0, depth - radius_bps);
  const double to = std::min(config_.band_bps, depth + radius_bps);
  return clamp01((to - from) / config_.band_bps);
}

double LiquidityDetector::distance_bps(PriceTicks a, PriceTicks b) const noexcept {
  return std::abs(static_cast<double>(a.v - b.v)) / mid_ * 1e4;
}

Cause LiquidityDetector::cause_of(std::int64_t executed, std::int64_t total) const noexcept {
  if (total <= 0) return Cause::Mixed;
  const double share = static_cast<double>(executed) / static_cast<double>(total);
  if (share >= config_.consumed_ratio) return Cause::LikelyConsumed;
  if (share <= config_.cancelled_ratio) return Cause::LikelyCancelled;
  return Cause::Mixed;
}

void LiquidityDetector::emit(LiquidityEvent event) {
  event.at_us = now_us_;
  event.bucket_ticks = width_;
  const auto add = [this](std::int64_t value) {
    for (int shift = 0; shift < 64; shift += 8) {
      digest_ = (digest_ ^ ((static_cast<std::uint64_t>(value) >> shift) & 0xffU)) *
                0x100000001b3ULL;
    }
  };
  for (const std::int64_t value :
       {static_cast<std::int64_t>(event.type), event.bucket_ticks,
        static_cast<std::int64_t>(event.side), event.price.v,
        event.to_price ? event.to_price->v : -1, event.at_us, event.qty.v, event.remaining.v,
        event.executed.v, event.threshold.v, static_cast<std::int64_t>(event.cause),
        static_cast<std::int64_t>(event.emptied), event.duration_us,
        static_cast<std::int64_t>(event.count)}) {
    add(value);
  }
  events_.push_back(event);
}

}  // namespace obl
