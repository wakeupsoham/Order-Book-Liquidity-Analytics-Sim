// End-to-end simulation: a fake exchange with a known true book, seen through a
// network that loses, repeats, reorders and corrupts messages, drops
// connections and answers snapshot requests late.
//
// The property that matters: whenever the synchronizer says LIVE, its book
// equals the exchange's true book at that update ID, everywhere it claims to
// know. It may be unavailable, but it may never be wrong.
#include <catch2/catch_test_macros.hpp>
#include <deque>
#include <map>
#include <random>
#include <variant>

#include "helpers.hpp"
#include "obl/synchronizer.hpp"

using namespace obl;
using namespace obl::test;

namespace {

using Truth = std::map<std::int64_t, std::int64_t>;

struct State {
  Truth bids;
  Truth asks;
};

class FakeExchange {
 public:
  explicit FakeExchange(std::mt19937_64& rng) : rng_(rng) {
    for (int i = 1; i <= 80; ++i) {
      state_.bids[centre_ - i] = pick(1, 50);
      state_.asks[centre_ + i] = pick(1, 50);
    }
    history_[id_] = state_;
  }

  DepthDiff advance() {
    DepthDiff d = diff(id_ + 1, id_ + static_cast<UpdateId>(pick(1, 6)));
    id_ = d.last_id;
    centre_ += pick(-1, 1);
    for (const auto& [p, q] : state_.bids) {
      if (p >= centre_) d.bids.push_back(level(p, 0));
    }
    for (const auto& [p, q] : state_.asks) {
      if (p <= centre_) d.asks.push_back(level(p, 0));
    }
    for (auto n = pick(1, 6); n > 0; --n) {
      const auto qty = pick(0, 3) == 0 ? 0 : pick(1, 50);
      if (pick(0, 1) == 0) {
        d.bids.push_back(level(centre_ - pick(1, 80), qty));
      } else {
        d.asks.push_back(level(centre_ + pick(1, 80), qty));
      }
    }
    write(state_.bids, d.bids);
    write(state_.asks, d.asks);
    history_[id_] = state_;
    if (history_.size() > 400) history_.erase(history_.begin());
    return d;
  }

  /// A snapshot as of now, truncated to the best `limit` levels per side.
  [[nodiscard]] DepthSnapshot snapshot_now(std::size_t limit) const {
    DepthSnapshot s;
    s.last_update_id = id_;
    s.limit = limit;
    for (auto it = state_.bids.rbegin(); it != state_.bids.rend() && s.bids.size() < limit; ++it) {
      s.bids.push_back(level(it->first, it->second));
    }
    for (auto it = state_.asks.begin(); it != state_.asks.end() && s.asks.size() < limit; ++it) {
      s.asks.push_back(level(it->first, it->second));
    }
    return s;
  }

  [[nodiscard]] const State* at(UpdateId id) const {
    const auto it = history_.find(id);
    return it == history_.end() ? nullptr : &it->second;
  }

 private:
  std::int64_t pick(std::int64_t lo, std::int64_t hi) {
    return std::uniform_int_distribution<std::int64_t>(lo, hi)(rng_);
  }
  static void write(Truth& side, const std::vector<Level>& levels) {
    for (const Level& l : levels) {
      if (l.qty.v == 0) {
        side.erase(l.price.v);
      } else {
        side[l.price.v] = l.qty.v;
      }
    }
  }

  std::mt19937_64& rng_;
  std::int64_t centre_ = 10'000;
  UpdateId id_ = 1000;
  State state_;
  std::map<UpdateId, State> history_;
};

/// Restricts a side to the range the engine claims to know.
template <class Side>
Truth known_part(const Side& side, const KnownRange& range) {
  Truth out;
  for (const auto& [price, qty] : side) {
    if constexpr (std::is_same_v<Side, Truth>) {
      if (range.contains(PriceTicks{price})) out.emplace(price, qty);
    } else {
      if (range.contains(price)) out.emplace(price.v, qty.v);
    }
  }
  return out;
}

struct Faults {
  double drop{};
  double duplicate{};
  double swap{};
  double reject{};
  double disconnect{};
  double snapshot_fail{};
};

struct Outcome {
  std::uint64_t digest{};  ///< over every step, for determinism checks
  int live_checks{};
  int steps{};
  SyncStats stats;
  SyncState final_state{};
};

Outcome simulate(std::uint64_t seed, const Faults& faults, int steps) {
  std::mt19937_64 rng(seed);
  const auto chance = [&rng](double p) {
    return std::uniform_real_distribution<double>(0, 1)(rng) < p;
  };
  SyncConfig config;
  config.refresh_interval = 5 * kSecond;
  config.min_refresh_spacing = 2 * kSecond;
  config.error_retry = 5 * kSecond;
  BookSynchronizer sync(config);
  FakeExchange exchange(rng);

  struct Reply {
    MonoNs due;
    std::uint64_t id;
    std::optional<DepthSnapshot> snapshot;
  };
  std::deque<Reply> replies;
  std::optional<std::uint64_t> connecting;
  std::optional<std::uint64_t> connected;
  std::optional<DepthDiff> held;  // delivered after its successor
  Outcome out;
  MonoNs now = 0;

  const auto handle = [&](const Step& step) {
    for (const auto& t : step.transitions) {
      out.digest = out.digest * 1'000'003 + static_cast<std::uint64_t>(t.to) * 31 +
                   static_cast<std::uint64_t>(t.reason);
    }
    for (const Action& action : step.actions) {
      if (const auto* connect = std::get_if<ConnectAction>(&action)) {
        connecting = connect->conn_id;
        connected.reset();
        held.reset();
      } else {
        // Taken now but delivered later: it arrives older than the stream.
        const auto& request = std::get<SnapshotAction>(action);
        const auto delay = static_cast<MonoNs>(rng() % 1200) * kMillisecond;
        std::optional<DepthSnapshot> body;
        if (!chance(faults.snapshot_fail)) body = exchange.snapshot_now(60);
        replies.push_back({now + delay, request.request_id, std::move(body)});
      }
    }
  };
  const auto deliver = [&](const DepthDiff& d) {
    handle(chance(faults.reject) ? sync.on_depth_rejected(now) : sync.on_depth(d, now));
  };

  handle(sync.start(now));
  for (int i = 0; i < steps; ++i) {
    now += 100 * kMillisecond;
    const DepthDiff d = exchange.advance();
    if (connecting) {
      connected = std::exchange(connecting, std::nullopt);
      handle(sync.on_connected(*connected, now));
    } else if (connected && chance(faults.disconnect)) {
      const auto lost = *std::exchange(connected, std::nullopt);
      handle(sync.on_disconnected(lost, now));
    }
    if (connected && !chance(faults.drop)) {
      if (!held && chance(faults.swap)) {
        held = d;
      } else {
        deliver(d);
        if (connected && chance(faults.duplicate)) deliver(d);
        if (const auto late = std::exchange(held, std::nullopt); late && connected) deliver(*late);
      }
    }
    while (!replies.empty() && replies.front().due <= now) {
      Reply reply = std::move(replies.front());
      replies.pop_front();
      handle(reply.snapshot ? sync.on_snapshot(reply.id, std::move(*reply.snapshot), now)
                            : sync.on_snapshot_failed(reply.id, now));
    }
    handle(sync.on_tick(now));

    if (const OrderBook* book = sync.live_book()) {
      const State* truth = exchange.at(book->last_update_id());
      INFO("seed " << seed << " step " << i << " update " << book->last_update_id());
      REQUIRE(truth != nullptr);
      REQUIRE(known_part(book->bids(), book->known_range()) ==
              known_part(truth->bids, book->known_range()));
      REQUIRE(known_part(book->asks(), book->known_range()) ==
              known_part(truth->asks, book->known_range()));
      ++out.live_checks;
      out.digest = out.digest * 1'000'003 + book->digest();
    }
    ++out.steps;
  }
  out.stats = sync.stats();
  out.final_state = sync.state();
  return out;
}

}  // namespace

TEST_CASE("a clean feed stays LIVE and passes every audit", "[sync][simulation]") {
  for (std::uint64_t seed = 1; seed <= 10; ++seed) {
    const Outcome out = simulate(seed, {}, 2000);
    CHECK(out.stats.resyncs == 0);
    CHECK(out.stats.audit_mismatches == 0);
    CHECK(out.stats.refreshes_ok > 20);
    CHECK(out.live_checks > out.steps - 50);
  }
}

TEST_CASE("a hostile network never produces a wrong LIVE book", "[sync][simulation]") {
  const Faults faults{.drop = 0.004,
                      .duplicate = 0.03,
                      .swap = 0.004,
                      .reject = 0.002,
                      .disconnect = 0.002,
                      .snapshot_fail = 0.2};
  std::uint64_t gaps = 0;
  std::uint64_t resyncs = 0;
  std::uint64_t duplicates = 0;
  std::uint64_t mismatches = 0;
  int live = 0;
  int steps = 0;
  for (std::uint64_t seed = 1; seed <= 40; ++seed) {
    const Outcome out = simulate(seed, faults, 2000);
    gaps += out.stats.sequence_gaps;
    resyncs += out.stats.resyncs;
    duplicates += out.stats.events_ignored_old;
    mismatches += out.stats.audit_mismatches;
    live += out.live_checks;
    steps += out.steps;
  }
  WARN("faulty network: LIVE " << live << "/" << steps << " steps, " << gaps << " gaps, "
                               << resyncs << " resyncs, " << duplicates << " old events ignored");
  CHECK(gaps > 100);  // the faults really happened
  CHECK(mismatches == 0);
  CHECK(live > steps / 2);  // and it recovered from them
}

TEST_CASE("identical inputs give identical states and books", "[sync][simulation][replay]") {
  const Faults faults{.drop = 0.01, .duplicate = 0.02, .swap = 0.01, .reject = 0.005,
                      .disconnect = 0.005, .snapshot_fail = 0.2};
  for (std::uint64_t seed = 100; seed < 105; ++seed) {
    CHECK(simulate(seed, faults, 1500).digest == simulate(seed, faults, 1500).digest);
  }
  CHECK(simulate(100, faults, 1500).digest != simulate(101, faults, 1500).digest);
}
