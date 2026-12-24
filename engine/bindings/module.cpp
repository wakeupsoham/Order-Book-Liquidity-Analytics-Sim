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

#include <stdexcept>
#include <string>

#include "obl/decimal.hpp"
#include "obl/synchronizer.hpp"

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

  using Sync = BookSynchronizer;
  nb::class_<Sync>(m, "Synchronizer")
      .def(nb::init<SyncConfig>(), "config"_a = SyncConfig{})
      .def("start", &Sync::start, "now"_a)
      .def("on_connected", &Sync::on_connected, "conn_id"_a, "now"_a)
      .def("on_disconnected", &Sync::on_disconnected, "conn_id"_a, "now"_a)
      .def(
          "on_depth",
          [](Sync& self, UpdateId first_id, UpdateId last_id,
             std::optional<std::int64_t> exchange_ts_us, const Levels& bids, const Levels& asks,
             MonoNs now) {
            return self.on_depth({first_id, last_id, exchange_ts_us, bids.items, asks.items}, now);
          },
          "first_id"_a, "last_id"_a, "exchange_ts_us"_a.none(), "bids"_a, "asks"_a, "now"_a)
      .def("on_depth_rejected", &Sync::on_depth_rejected, "now"_a)
      .def(
          "on_snapshot",
          [](Sync& self, std::uint64_t request_id, UpdateId last_update_id, std::size_t limit,
             const Levels& bids, const Levels& asks, MonoNs now) {
            return self.on_snapshot(request_id, {last_update_id, limit, bids.items, asks.items},
                                    now);
          },
          "request_id"_a, "last_update_id"_a, "limit"_a, "bids"_a, "asks"_a, "now"_a)
      .def("on_snapshot_failed", &Sync::on_snapshot_failed, "request_id"_a, "now"_a)
      .def("on_tick", &Sync::on_tick, "now"_a)
      .def_prop_ro("state", [](const Sync& self) { return to_string(self.state()); })
      .def_prop_ro("valid", &Sync::valid)
      .def(
          "view",
          [](const Sync& self, std::size_t n) -> std::optional<BookView> {
            const OrderBook* book = self.last_known_book();
            if (book == nullptr) return std::nullopt;
            return BookView{self.valid(),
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
          [](const Sync& self) -> std::uint64_t {
            const OrderBook* book = self.last_known_book();
            return book == nullptr ? 0 : book->digest();
          },
          "Hash of the whole book; 0 if there is no book.")
      .def("stats", [](const Sync& self) {
        const SyncStats& s = self.stats();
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
