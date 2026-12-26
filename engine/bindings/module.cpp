// Python bindings. Everything returned is an independent copy: Python never
// holds a reference into the engine's live book.
#include <nanobind/nanobind.h>
#include <nanobind/operators.h>
#include <nanobind/stl/optional.h>
#include <nanobind/stl/pair.h>
#include <nanobind/stl/string.h>
#include <nanobind/stl/string_view.h>
#include <nanobind/stl/variant.h>
#include <nanobind/stl/vector.h>

#include <bit>
#include <stdexcept>
#include <string>

#include "obl/decimal.hpp"
#include "obl/symbol_engine.hpp"

namespace nb = nanobind;
using namespace nb::literals;
using namespace obl;

namespace {

std::string_view describe(DecimalError error) noexcept {
  switch (error) {
    case DecimalError::Empty: return "empty";
    case DecimalError::Negative: return "negative";
    case DecimalError::BadCharacter: return "not a plain decimal";
    case DecimalError::TooPrecise: return "finer than the instrument's scale";
    case DecimalError::Overflow: return "too large";
    case DecimalError::BadScale: return "invalid scale";
  }
  return "unknown";
}

template <class T>
T unwrap(const Result<T, DecimalError>& result, std::string_view text) {
  if (result) return result.value();
  throw std::invalid_argument("bad decimal '" + std::string(text.substr(0, 40)) +
                              "': " + std::string(describe(result.error())));
}

/// Immutable list of price levels, kept in C++ to avoid converting every level
/// to Python objects on the hot path.
struct Levels {
  std::vector<Level> items;
  bool operator==(const Levels&) const = default;
};

/// An immutable copy of the top of the book.
struct BookView {
  bool valid;
  UpdateId last_update_id;
  Levels bids;
  Levels asks;
  std::size_t bid_levels;
  std::size_t ask_levels;
  std::optional<double> coverage_bps;
};

nb::dict to_dict(const BookMetrics& b) {
  nb::dict out;
  out["mid"] = b.mid;
  out["spread"] = b.spread.v;
  out["spread_bps"] = b.spread_bps;
  out["microprice"] = b.microprice;
  out["microprice_minus_mid"] = b.microprice_minus_mid;
  out["imbalance"] = b.imbalance;
  out["weighted_imbalance"] = b.weighted_imbalance;
  nb::list bands;
  for (const BandDepth& d : b.bands) {
    nb::dict band;
    band["bps"] = d.bps;
    band["bid_qty"] = d.bid.v;
    band["ask_qty"] = d.ask.v;
    band["complete"] = d.complete;
    band["imbalance"] = d.imbalance;
    bands.append(band);
  }
  out["bands"] = bands;
  return out;
}

nb::object to_dict(const std::optional<Concentration>& c) {
  if (!c) return nb::none();
  nb::dict out;
  out["hhi"] = c->hhi;
  out["top_share"] = c->top_share;
  out["largest_price"] = c->largest.price.v;
  out["largest_qty"] = c->largest.qty.v;
  out["buckets"] = c->buckets;
  return out;
}

nb::dict to_dict(const WindowMetrics& w) {
  nb::dict out;
  out["window_s"] = w.window_s;
  out["coverage"] = w.coverage;
  out["spread_bps_mean"] = w.spread_bps_mean;
  out["spread_bps_stddev"] = w.spread_bps_stddev;
  out["realized_vol_bps"] = w.realized_vol_bps;
  out["imbalance_mean"] = w.imbalance_mean;
  out["imbalance_stddev"] = w.imbalance_stddev;
  out["concentration_mean"] = w.concentration_mean;
  out["buy_qty"] = w.trades.buy_qty;
  out["sell_qty"] = w.trades.sell_qty;
  out["buy_count"] = w.trades.buy_count;
  out["sell_count"] = w.trades.sell_count;
  out["large_count"] = w.trades.large_count;
  out["mean_trade_qty"] = w.trades.mean_qty;
  out["trade_imbalance"] = w.trades.imbalance;
  out["ofi"] = w.ofi.ofi;
  out["ofi_updates"] = w.ofi.updates;
  out["ofi_normalized"] = w.ofi.normalized;
  return out;
}

std::optional<std::int64_t> lots(const std::optional<QtyLots>& q) {
  return q ? std::optional{q->v} : std::nullopt;
}

nb::dict to_dict(const DetectorView& d) {
  nb::dict out;
  out["bucket_ticks"] = d.bucket_ticks;
  out["significant_qty"] = lots(d.significant_qty);
  out["large_qty"] = lots(d.large_qty);
  nb::list walls;
  for (const Wall& w : d.walls) {
    nb::dict wall;
    wall["bucket_ticks"] = w.bucket_ticks;
    wall["side"] = w.side == Side::Bid ? "bid" : "ask";
    wall["price"] = w.price.v;
    wall["qty"] = w.qty.v;
    wall["peak_qty"] = w.peak.v;
    wall["executed_qty"] = w.executed.v;
    wall["opened_us"] = w.opened_us;
    walls.append(wall);
  }
  out["walls"] = walls;
  out["changes"] = d.stats.changes;
  out["trades_matched"] = d.stats.trades_matched;
  out["trades_late"] = d.stats.trades_late;
  out["view_errors"] = d.stats.view_errors;
  return out;
}

nb::dict to_dict(const LiquidityEvent& e) {
  nb::dict out;
  out["type"] = to_string(e.type);
  out["bucket_ticks"] = e.bucket_ticks;
  out["side"] = e.side == Side::Bid ? "bid" : "ask";
  out["price"] = e.price.v;
  out["to_price"] = e.to_price ? std::optional{e.to_price->v} : std::nullopt;
  out["at_us"] = e.at_us;
  out["qty"] = e.qty.v;
  out["remaining_qty"] = e.remaining.v;
  out["executed_qty"] = e.executed.v;
  out["threshold_qty"] = e.threshold.v;
  out["cause"] = to_string(e.cause);
  out["emptied"] = e.emptied;
  out["duration_us"] = e.duration_us;
  out["count"] = e.count;
  out["score"] = e.score;
  return out;
}

nb::dict to_dict(const AnalyticsSnapshot& s) {
  nb::dict out;
  out["book"] = s.book ? nb::object(to_dict(*s.book)) : nb::none();
  out["bid_concentration"] = to_dict(s.bid_concentration);
  out["ask_concentration"] = to_dict(s.ask_concentration);
  nb::list windows;
  for (const WindowMetrics& w : s.windows) windows.append(to_dict(w));
  out["windows"] = windows;
  nb::list detectors;
  for (const DetectorView& d : s.detectors) detectors.append(to_dict(d));
  out["detectors"] = detectors;
  return out;
}

}  // namespace

NB_MODULE(_core, m) {
  m.def(
      "parse_decimal",
      [](std::string_view text, int decimals) {
        return unwrap(parse_decimal(text, decimals), text);
      },
      "text"_a, "decimals"_a);
  m.def(
      "decimals_from_increment",
      [](std::string_view text) { return unwrap(decimals_from_increment(text), text); }, "text"_a);
  m.def("format_decimal", &format_decimal, "value"_a, "decimals"_a);

  nb::class_<Levels>(m, "Levels")
      .def_static(
          "from_strings",
          [](const std::vector<std::pair<std::string_view, std::string_view>>& pairs,
             int price_decimals, int qty_decimals) {
            const InstrumentScale scale{price_decimals, qty_decimals};
            Levels out;
            out.items.reserve(pairs.size());
            for (const auto& [price, qty] : pairs) {
              out.items.push_back({unwrap(scale.price(price), price), unwrap(scale.qty(qty), qty)});
            }
            return out;
          },
          "pairs"_a, "price_decimals"_a, "qty_decimals"_a)
      .def_static(
          "from_ints",
          [](const std::vector<std::int64_t>& prices, const std::vector<std::int64_t>& qtys) {
            if (prices.size() != qtys.size()) {
              throw std::invalid_argument("prices and quantities differ in length");
            }
            Levels out;
            out.items.reserve(prices.size());
            for (std::size_t i = 0; i < prices.size(); ++i) {
              out.items.push_back({PriceTicks{prices[i]}, QtyLots{qtys[i]}});
            }
            return out;
          },
          "prices"_a, "qtys"_a)
      .def_prop_ro("prices",
                   [](const Levels& self) {
                     std::vector<std::int64_t> out;
                     out.reserve(self.items.size());
                     for (const Level& l : self.items) out.push_back(l.price.v);
                     return out;
                   })
      .def_prop_ro("qtys",
                   [](const Levels& self) {
                     std::vector<std::int64_t> out;
                     out.reserve(self.items.size());
                     for (const Level& l : self.items) out.push_back(l.qty.v);
                     return out;
                   })
      .def("__len__", [](const Levels& self) { return self.items.size(); })
      .def("__eq__", [](const Levels& a, const Levels& b) { return a == b; }, nb::is_operator());

  nb::class_<SyncConfig>(m, "SyncConfig")
      .def(nb::init<>())
      .def_rw("stale_after", &SyncConfig::stale_after)
      .def_rw("reconnect_after", &SyncConfig::reconnect_after)
      .def_rw("connect_timeout", &SyncConfig::connect_timeout)
      .def_rw("snapshot_timeout", &SyncConfig::snapshot_timeout)
      .def_rw("backoff_base", &SyncConfig::backoff_base)
      .def_rw("backoff_max", &SyncConfig::backoff_max)
      .def_rw("error_retry", &SyncConfig::error_retry)
      .def_rw("stable_after", &SyncConfig::stable_after)
      .def_rw("max_failures", &SyncConfig::max_failures)
      .def_rw("max_buffered", &SyncConfig::max_buffered)
      .def_rw("history", &SyncConfig::history)
      .def_rw("refresh_interval", &SyncConfig::refresh_interval)
      .def_rw("min_refresh_spacing", &SyncConfig::min_refresh_spacing)
      .def_rw("min_coverage_bps", &SyncConfig::min_coverage_bps);

  nb::class_<MetricsConfig>(m, "MetricsConfig")
      .def(nb::init<>())
      .def_rw("imbalance_levels", &MetricsConfig::imbalance_levels)
      .def_rw("depth_bands_bps", &MetricsConfig::depth_bands_bps)
      .def_rw("weight_half_life_bps", &MetricsConfig::weight_half_life_bps)
      .def_rw("weight_band_bps", &MetricsConfig::weight_band_bps);
  nb::class_<DetectorConfig>(m, "DetectorConfig")
      .def(nb::init<>())
      .def_rw("band_bps", &DetectorConfig::band_bps)
      .def_rw("holdback_ms", &DetectorConfig::holdback_ms)
      .def_rw("baseline_s", &DetectorConfig::baseline_s)
      .def_rw("warmup_s", &DetectorConfig::warmup_s)
      .def_rw("significant_quantile", &DetectorConfig::significant_quantile)
      .def_rw("large_quantile", &DetectorConfig::large_quantile)
      .def_rw("min_qty", &DetectorConfig::min_qty)
      .def_rw("local_ratio", &DetectorConfig::local_ratio)
      .def_rw("local_neighbours", &DetectorConfig::local_neighbours)
      .def_rw("wall_persistence_ms", &DetectorConfig::wall_persistence_ms)
      .def_rw("wall_exit_ratio", &DetectorConfig::wall_exit_ratio)
      .def_rw("consumed_ratio", &DetectorConfig::consumed_ratio)
      .def_rw("cancelled_ratio", &DetectorConfig::cancelled_ratio)
      .def_rw("migration_window_ms", &DetectorConfig::migration_window_ms)
      .def_rw("migration_distance_bps", &DetectorConfig::migration_distance_bps)
      .def_rw("migration_similarity", &DetectorConfig::migration_similarity)
      .def_rw("spoof_max_life_ms", &DetectorConfig::spoof_max_life_ms)
      .def_rw("spoof_max_executed", &DetectorConfig::spoof_max_executed)
      .def_rw("spoof_max_mid_move_bps", &DetectorConfig::spoof_max_mid_move_bps)
      .def_rw("spoof_zone_bps", &DetectorConfig::spoof_zone_bps)
      .def_rw("spoof_lookback_ms", &DetectorConfig::spoof_lookback_ms)
      .def_rw("spoof_min_repeats", &DetectorConfig::spoof_min_repeats)
      .def_rw("spoof_cooldown_ms", &DetectorConfig::spoof_cooldown_ms)
      .def_rw("absorption_volume_ratio", &DetectorConfig::absorption_volume_ratio)
      .def_rw("absorption_retained", &DetectorConfig::absorption_retained)
      .def_rw("absorption_flow_share", &DetectorConfig::absorption_flow_share)
      .def_rw("absorption_gap_ms", &DetectorConfig::absorption_gap_ms)
      .def_rw("absorption_window_ms", &DetectorConfig::absorption_window_ms);
  nb::class_<AnalyticsConfig>(m, "AnalyticsConfig")
      .def(nb::init<>())
      .def_rw("metrics", &AnalyticsConfig::metrics)
      .def_rw("detector", &AnalyticsConfig::detector)
      .def_rw("bucket_ticks", &AnalyticsConfig::bucket_ticks)
      .def_rw("auto_bucket_bps", &AnalyticsConfig::auto_bucket_bps)
      .def_rw("windows_s", &AnalyticsConfig::windows_s)
      .def_rw("sample_ms", &AnalyticsConfig::sample_ms)
      .def_rw("return_ms", &AnalyticsConfig::return_ms)
      .def_rw("rolling_levels", &AnalyticsConfig::rolling_levels)
      .def_rw("concentration_band_bps", &AnalyticsConfig::concentration_band_bps)
      .def_rw("large_trade_multiple", &AnalyticsConfig::large_trade_multiple)
      .def_rw("large_trade_min_history", &AnalyticsConfig::large_trade_min_history);
  m.attr("ANALYTICS_VERSION") = kAnalyticsVersion;

  nb::class_<Transition>(m, "Transition")
      .def_prop_ro("from_state", [](const Transition& t) { return to_string(t.from); })
      .def_prop_ro("to_state", [](const Transition& t) { return to_string(t.to); })
      .def_prop_ro("reason", [](const Transition& t) { return to_string(t.reason); })
      .def_ro("at", &Transition::at);
  nb::class_<ConnectAction>(m, "ConnectAction").def_ro("conn_id", &ConnectAction::conn_id);
  nb::class_<SnapshotAction>(m, "SnapshotAction")
      .def_ro("request_id", &SnapshotAction::request_id)
      .def_ro("refresh", &SnapshotAction::refresh);
  nb::class_<Step>(m, "Step")
      .def_ro("transitions", &Step::transitions)
      .def_ro("actions", &Step::actions);

  nb::class_<BookView>(m, "BookView")
      .def_ro("valid", &BookView::valid)
      .def_ro("last_update_id", &BookView::last_update_id)
      .def_ro("bids", &BookView::bids)
      .def_ro("asks", &BookView::asks)
      .def_ro("bid_levels", &BookView::bid_levels)
      .def_ro("ask_levels", &BookView::ask_levels)
      .def_ro("coverage_bps", &BookView::coverage_bps);

  nb::class_<HeatmapConfig>(m, "HeatmapConfig")
      .def(nb::init<>())
      .def_rw("column_ms", &HeatmapConfig::column_ms)
      .def_rw("bin_bps", &HeatmapConfig::bin_bps)
      .def_rw("band_bps", &HeatmapConfig::band_bps);
  nb::class_<HeatmapColumn>(m, "HeatmapColumn")
      .def_ro("index", &HeatmapColumn::index)
      .def_ro("start_ns", &HeatmapColumn::start)
      .def_ro("end_ns", &HeatmapColumn::end)
      .def_ro("bin_ticks", &HeatmapColumn::bin_ticks)
      .def_prop_ro("best_bid", [](const HeatmapColumn& c) { return c.best_bid.v; })
      .def_prop_ro("best_ask", [](const HeatmapColumn& c) { return c.best_ask.v; })
      .def_prop_ro("bid_first_bin", [](const HeatmapColumn& c) { return c.bids.first_bin; })
      .def_prop_ro("bid_rows", [](const HeatmapColumn& c) { return c.bids.average.size(); })
      .def_prop_ro("ask_first_bin", [](const HeatmapColumn& c) { return c.asks.first_bin; })
      .def_prop_ro("ask_rows", [](const HeatmapColumn& c) { return c.asks.average.size(); })
      .def(
          "cells",
          [](const HeatmapColumn& c, double lot_size) {
            static_assert(std::endian::native == std::endian::little);
            std::vector<float> out;
            out.reserve(2 * (c.bids.average.size() + c.asks.average.size()));
            for (const auto* part : {&c.bids.average, &c.bids.peak, &c.asks.average, &c.asks.peak}) {
              for (const float lots : *part) {
                out.push_back(static_cast<float>(static_cast<double>(lots) * lot_size));
              }
            }
            return nb::bytes(out.data(), out.size() * sizeof(float));
          },
          "lot_size"_a,
          "Little-endian float32: bid averages, bid peaks, ask averages, ask peaks.");

  using Engine = SymbolEngine;
  nb::class_<Engine>(m, "SymbolEngine")
      .def(nb::init<SyncConfig, AnalyticsConfig, std::optional<HeatmapConfig>>(),
           "sync"_a = SyncConfig{}, "analytics"_a = AnalyticsConfig{}, "heatmap"_a = nb::none())
      .def("start", &Engine::start, "now"_a)
      .def("on_connected", &Engine::on_connected, "conn_id"_a, "now"_a)
      .def("on_disconnected", &Engine::on_disconnected, "conn_id"_a, "now"_a)
      .def(
          "on_depth",
          [](Engine& self, UpdateId first_id, UpdateId last_id,
             std::optional<std::int64_t> exchange_ts_us, const Levels& bids, const Levels& asks,
             MonoNs now) {
            return self.on_depth({first_id, last_id, exchange_ts_us, bids.items, asks.items}, now);
          },
          "first_id"_a, "last_id"_a, "exchange_ts_us"_a.none(), "bids"_a, "asks"_a, "now"_a)
      .def("on_depth_rejected", &Engine::on_depth_rejected, "now"_a)
      .def(
          "on_snapshot",
          [](Engine& self, std::uint64_t request_id, UpdateId last_update_id, std::size_t limit,
             const Levels& bids, const Levels& asks, MonoNs now) {
            return self.on_snapshot(request_id, {last_update_id, limit, bids.items, asks.items},
                                    now);
          },
          "request_id"_a, "last_update_id"_a, "limit"_a, "bids"_a, "asks"_a, "now"_a)
      .def("on_snapshot_failed", &Engine::on_snapshot_failed, "request_id"_a, "now"_a)
      .def("on_tick", &Engine::on_tick, "now"_a)
      .def(
          "on_trade",
          [](Engine& self, std::int64_t price, std::int64_t qty, std::int64_t trade_ts_us,
             bool buyer_is_maker, MonoNs now) {
            self.on_trade({PriceTicks{price}, QtyLots{qty}, trade_ts_us, buyer_is_maker}, now);
          },
          "price"_a, "qty"_a, "trade_ts_us"_a, "buyer_is_maker"_a, "now"_a)
      .def(
          "on_quote",
          [](Engine& self, const Levels& bids, const Levels& asks, MonoNs now) {
            const auto best = [](const Levels& side) -> std::optional<Level> {
              if (side.items.empty()) return std::nullopt;
              return side.items.front();
            };
            self.on_quote({best(bids), best(asks)}, now);
          },
          "bids"_a, "asks"_a, "now"_a)
      .def(
          "metrics", [](Engine& self) { return to_dict(self.metrics()); },
          "All metrics now. Prices are in ticks and quantities in lots.")
      .def(
          "take_events",
          [](Engine& self) {
            nb::list out;
            for (const LiquidityEvent& e : self.take_events()) out.append(to_dict(e));
            return out;
          },
          "Liquidity events since the last call. They accumulate until collected.")
      .def("take_heatmap_columns", &Engine::take_heatmap_columns,
           "Heat map columns finished since the last call.")
      .def(
          "analytics_digest",
          [](const Engine& self) { return self.analytics().digest(); },
          "Hash of every event and flow total so far.")
      .def_prop_ro("state", [](const Engine& self) { return to_string(self.sync().state()); })
      .def_prop_ro("valid", [](const Engine& self) { return self.sync().valid(); })
      .def(
          "view",
          [](const Engine& self, std::size_t n) -> std::optional<BookView> {
            const OrderBook* book = self.sync().last_known_book();
            if (book == nullptr) return std::nullopt;
            return BookView{self.sync().valid(),
                            book->last_update_id(),
                            {book->top(Side::Bid, n)},
                            {book->top(Side::Ask, n)},
                            book->level_count(Side::Bid),
                            book->level_count(Side::Ask),
                            book->coverage_bps()};
          },
          "n"_a, "Copy of the best n levels per side, or None if there is no book.")
      .def(
          "digest",
          [](const Engine& self) -> std::uint64_t {
            const OrderBook* book = self.sync().last_known_book();
            return book == nullptr ? 0 : book->digest();
          },
          "Hash of the whole book; 0 if there is no book.")
      .def("stats", [](const Engine& self) {
        const SyncStats& s = self.sync().stats();
        nb::dict out;
        out["events_applied"] = s.events_applied;
        out["events_ignored_old"] = s.events_ignored_old;
        out["events_ignored_state"] = s.events_ignored_state;
        out["events_rejected"] = s.events_rejected;
        out["sequence_gaps"] = s.sequence_gaps;
        out["resyncs"] = s.resyncs;
        out["responses_ignored"] = s.responses_ignored;
        out["refreshes_ok"] = s.refreshes_ok;
        out["refreshes_failed"] = s.refreshes_failed;
        out["audit_mismatches"] = s.audit_mismatches;
        return out;
      });
}
