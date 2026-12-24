#include "obl/flow.hpp"

namespace obl {

void TradeFlow::push(MonoNs now, const Trade& trade, bool large) {
  expire(now);
  const bool buy = trade.resting_side() == Side::Ask;
  trades_.push_back({now, trade.qty.v, buy, large});
  (buy ? buy_ : sell_) += trade.qty.v;
  buys_ += buy ? 1 : 0;
  large_ += large ? 1 : 0;
}

void TradeFlow::expire(MonoNs now) {
  while (!trades_.empty() && trades_.front().at <= now - window_) {
    const Entry& e = trades_.front();
    (e.buy ? buy_ : sell_) -= e.qty;
    buys_ -= e.buy ? 1 : 0;
    large_ -= e.large ? 1 : 0;
    trades_.pop_front();
  }
}

double TradeFlow::mean_qty() const noexcept {
  return static_cast<double>(buy_ + sell_) / static_cast<double>(trades_.size());
}

TradeFlowStats TradeFlow::stats() const noexcept {
  TradeFlowStats out;
  out.buy_qty = saturate(buy_);
  out.sell_qty = saturate(sell_);
  out.buy_count = buys_;
  out.sell_count = trades_.size() - buys_;
  out.large_count = large_;
  if (!trades_.empty()) {
    out.mean_qty = mean_qty();
    out.imbalance = static_cast<double>(buy_ - sell_) / static_cast<double>(buy_ + sell_);
  }
  return out;
}

std::int64_t ofi_contribution(const Level& bid0, const Level& ask0, const Level& bid1,
                              const Level& ask1) noexcept {
  std::int64_t e = 0;
  if (bid1.price >= bid0.price) e += bid1.qty.v;
  if (bid1.price <= bid0.price) e -= bid0.qty.v;
  if (ask1.price <= ask0.price) e -= ask1.qty.v;
  if (ask1.price >= ask0.price) e += ask0.qty.v;
  return e;
}

void OrderFlowImbalance::push(MonoNs now, std::int64_t contribution, std::int64_t best_depth_sum) {
  expire(now);
  entries_.push_back({now, contribution, best_depth_sum});
  ofi_ += contribution;
  depth_ += best_depth_sum;
}

void OrderFlowImbalance::expire(MonoNs now) {
  while (!entries_.empty() && entries_.front().at <= now - window_) {
    ofi_ -= entries_.front().contribution;
    depth_ -= entries_.front().depth;
    entries_.pop_front();
  }
}

OfiStats OrderFlowImbalance::stats() const noexcept {
  OfiStats out{saturate(ofi_), entries_.size(), std::nullopt};
  if (depth_ > 0) {
    const double mean_depth =
        static_cast<double>(depth_) / (2.0 * static_cast<double>(entries_.size()));
    out.normalized = static_cast<double>(ofi_) / mean_depth;
  }
  return out;
}

}  // namespace obl
