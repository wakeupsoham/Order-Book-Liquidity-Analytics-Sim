#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <utility>
#include <variant>

#include "helpers.hpp"
#include "obl/synchronizer.hpp"

using namespace obl;
using namespace obl::test;

namespace {

constexpr MonoNs ms(std::int64_t n) { return n * kMillisecond; }
constexpr MonoNs sec(std::int64_t n) { return n * kSecond; }

std::vector<SyncState> path(const Step& step) {
  std::vector<SyncState> out;
  for (const auto& t : step.transitions) out.push_back(t.to);
  return out;
}

const SnapshotAction& snapshot_action(const Step& step) {
  REQUIRE(step.actions.size() == 1);
  REQUIRE(std::holds_alternative<SnapshotAction>(step.actions[0]));
  return std::get<SnapshotAction>(step.actions[0]);
}

std::uint64_t connect_action(const Step& step) {
  REQUIRE(step.actions.size() == 1);
  REQUIRE(std::holds_alternative<ConnectAction>(step.actions[0]));
  return std::get<ConnectAction>(step.actions[0]).conn_id;
}

DepthSnapshot snap(UpdateId id) { return snapshot(id, {level(99, 10)}, {level(101, 10)}); }

/// Drives a synchronizer to LIVE at update 110, time 100 ms.
struct Fixture {
  explicit Fixture(SyncConfig config = {}) : sync(config) {
    conn = connect_action(sync.start(0));
    sync.on_connected(conn, 0);
    const auto id = snapshot_action(sync.on_depth(diff(96, 100), 0)).request_id;
    sync.on_snapshot(id, snap(100), ms(50));
    sync.on_depth(diff(101, 110), ms(100));
    REQUIRE(sync.state() == SyncState::Live);
  }
  BookSynchronizer sync;
  std::uint64_t conn{};
};

}  // namespace

TEST_CASE("the documented sequence reaches LIVE", "[sync]") {
  BookSynchronizer sync;
  const auto conn = connect_action(sync.start(0));
  CHECK(sync.state() == SyncState::Connecting);
  CHECK(sync.live_book() == nullptr);

  auto step = sync.on_connected(conn, 1);
  CHECK(path(step) == std::vector{SyncState::Buffering});
  CHECK(step.actions.empty());  // no snapshot until an event is buffered

  const auto request = snapshot_action(sync.on_depth(diff(96, 100, {level(98, 5)}), 2));
  CHECK_FALSE(request.refresh);
  CHECK(sync.on_depth(diff(101, 105, {level(97, 5)}), 3).actions.empty());

  step = sync.on_snapshot(request.request_id, snap(100), 4);
  CHECK(path(step) == std::vector{SyncState::Syncing, SyncState::Live});
  CHECK(step.transitions.back().reason == Reason::Bridged);
  REQUIRE(sync.live_book() != nullptr);
  CHECK(sync.valid());
  CHECK(sync.live_book()->last_update_id() == 105);
  // The covered event was dropped, the bridging one applied.
  CHECK(sync.live_book()->quantity_at(Side::Bid, PriceTicks{98}) == QtyLots{0});
  CHECK(sync.live_book()->quantity_at(Side::Bid, PriceTicks{97}) == QtyLots{5});
}

TEST_CASE("bridging accepts both contiguous and straddling events", "[sync]") {
  // U = L + 1 is what Binance actually sends, although its docs describe the
  // snapshot ID as lying within [U, u].
  const auto [first, last] = GENERATE_COPY(std::pair<UpdateId, UpdateId>{101, 110},
                                           std::pair<UpdateId, UpdateId>{95, 110});
  BookSynchronizer sync;
  sync.on_connected(connect_action(sync.start(0)), 0);
  const auto id = snapshot_action(sync.on_depth(diff(90, 94), 0)).request_id;
  if (first == 101) sync.on_depth(diff(95, 100), 0);
  sync.on_depth(diff(first, last), 0);
  sync.on_snapshot(id, snap(100), 1);
  CHECK(sync.state() == SyncState::Live);
  CHECK(sync.live_book()->last_update_id() == 110);
}

TEST_CASE("without a bridging event the book waits in SYNCING", "[sync]") {
  BookSynchronizer sync;
  sync.on_connected(connect_action(sync.start(0)), 0);
  const auto id = snapshot_action(sync.on_depth(diff(96, 100), 0)).request_id;
  sync.on_snapshot(id, snap(120), 1);
  CHECK(sync.state() == SyncState::Syncing);
  CHECK_FALSE(sync.valid());
  sync.on_depth(diff(101, 120), 2);
  CHECK(sync.state() == SyncState::Syncing);

  SECTION("the next event bridges") {
    sync.on_depth(diff(121, 125), 3);
    CHECK(sync.state() == SyncState::Live);
  }
  SECTION("a stream that never catches up is abandoned") {
    UpdateId id_low = 1;
    for (MonoNs t = ms(100); t < sec(16); t += ms(100)) {
      sync.on_depth(diff(id_low, id_low), t);  // always older than the snapshot
      sync.on_tick(t);
    }
    CHECK(sync.state() == SyncState::Connecting);
  }
}

TEST_CASE("a snapshot older than the buffer is fetched again", "[sync]") {
  BookSynchronizer sync;
  sync.on_connected(connect_action(sync.start(0)), 0);
  const auto first = snapshot_action(sync.on_depth(diff(200, 205), 0));
  auto step = sync.on_snapshot(first.request_id, snap(100), ms(1));
  CHECK(path(step) == std::vector{SyncState::Syncing, SyncState::Buffering});
  const auto second = snapshot_action(step);
  CHECK(second.request_id != first.request_id);
  sync.on_snapshot(second.request_id, snap(203), ms(2));
  CHECK(sync.state() == SyncState::Live);  // the buffered event was kept
}

TEST_CASE("a sequence gap resynchronizes", "[sync][failure]") {
  Fixture f;
  auto step = f.sync.on_depth(diff(115, 120), ms(200));
  CHECK(path(step) == std::vector{SyncState::Resyncing, SyncState::Buffering});
  CHECK(step.transitions[0].reason == Reason::SequenceGap);
  CHECK(f.sync.live_book() == nullptr);
  CHECK(f.sync.last_known_book() == nullptr);
  CHECK(f.sync.stats().sequence_gaps == 1);

  const auto id = snapshot_action(f.sync.on_depth(diff(121, 125), ms(300))).request_id;
  f.sync.on_snapshot(id, snap(122), ms(400));
  CHECK(f.sync.state() == SyncState::Live);
}

TEST_CASE("a gap inside the buffer is detected", "[sync][failure]") {
  BookSynchronizer sync;
  sync.on_connected(connect_action(sync.start(0)), 0);
  const auto id = snapshot_action(sync.on_depth(diff(96, 101), 0)).request_id;
  sync.on_depth(diff(105, 110), 1);
  const auto step = sync.on_snapshot(id, snap(100), 2);
  CHECK(step.transitions.back().reason == Reason::SequenceGap);
  CHECK_FALSE(sync.valid());
}

TEST_CASE("duplicates and late events are ignored", "[sync][failure]") {
  Fixture f;
  const auto before = f.sync.live_book()->digest();
  CHECK(f.sync.on_depth(diff(101, 110, {level(98, 9)}), ms(150)).transitions.empty());
  CHECK(f.sync.on_depth(diff(96, 100, {level(98, 9)}), ms(160)).transitions.empty());
  CHECK(f.sync.live_book()->digest() == before);
  CHECK(f.sync.stats().events_ignored_old >= 2);
}

TEST_CASE("invalid events and rejected messages resynchronize", "[sync][failure]") {
  Fixture f;
  SECTION("negative quantity") {
    const auto step = f.sync.on_depth(diff(111, 111, {level(98, -1)}), ms(200));
    CHECK(step.transitions[0].reason == Reason::InvalidEvent);
  }
  SECTION("crossed") {
    const auto step = f.sync.on_depth(diff(111, 111, {level(150, 1)}), ms(200));
    CHECK(step.transitions[0].reason == Reason::LockedOrCrossed);
  }
  SECTION("rejected before reaching the engine") {
    const auto step = f.sync.on_depth_rejected(ms(200));
    CHECK(step.transitions[0].reason == Reason::InvalidEvent);
    CHECK(f.sync.stats().events_rejected == 1);
  }
  CHECK_FALSE(f.sync.valid());
}

TEST_CASE("silence makes the book STALE, then reconnects", "[sync][failure]") {
  Fixture f;  // last data at 100 ms
  CHECK(f.sync.on_tick(ms(2099)).transitions.empty());
  auto step = f.sync.on_tick(ms(2100));
  CHECK(path(step) == std::vector{SyncState::Stale});
  CHECK_FALSE(f.sync.valid());
  CHECK(f.sync.live_book() == nullptr);
  CHECK(f.sync.last_known_book() != nullptr);

  SECTION("a contiguous event restores LIVE") {
    step = f.sync.on_depth(diff(111, 115), sec(5));
    CHECK(path(step) == std::vector{SyncState::Live});
    CHECK(step.transitions[0].reason == Reason::DataResumed);
  }
  SECTION("a repeated event does not") {
    f.sync.on_depth(diff(101, 110), sec(5));
    CHECK(f.sync.state() == SyncState::Stale);
  }
  SECTION("a gap resynchronizes") {
    f.sync.on_depth(diff(113, 115), sec(5));
    CHECK(f.sync.state() == SyncState::Buffering);
  }
  SECTION("continued silence reconnects") {
    step = f.sync.on_tick(ms(15'100));
    CHECK(path(step) == std::vector{SyncState::Resyncing, SyncState::Connecting});
    CHECK(connect_action(step) != f.conn);
    CHECK(f.sync.last_known_book() == nullptr);
  }
}

TEST_CASE("repeats do not keep a silent feed LIVE", "[sync][failure]") {
  Fixture f;
  for (MonoNs t = ms(200); t <= ms(2100); t += ms(100)) {
    f.sync.on_depth(diff(101, 110), t);
    f.sync.on_tick(t);
  }
  CHECK(f.sync.state() == SyncState::Stale);
}

TEST_CASE("a lost connection discards the book and reconnects", "[sync][failure]") {
  Fixture f;
  const auto step = f.sync.on_disconnected(f.conn, ms(200));
  CHECK(path(step) == std::vector{SyncState::Resyncing, SyncState::Connecting});
  const auto next = connect_action(step);  // the first retry is immediate

  CHECK(f.sync.on_connected(f.conn, ms(210)).transitions.empty());  // the old ID is ignored
  CHECK(f.sync.on_disconnected(f.conn, ms(220)).transitions.empty());
  CHECK(path(f.sync.on_connected(next, ms(230))) == std::vector{SyncState::Buffering});
}

TEST_CASE("a snapshot from before a reconnect is ignored", "[sync][failure]") {
  BookSynchronizer sync;
  const auto conn = connect_action(sync.start(0));
  sync.on_connected(conn, 0);
  const auto old_request = snapshot_action(sync.on_depth(diff(96, 100), 0)).request_id;
  const auto next = connect_action(sync.on_disconnected(conn, 1));
  sync.on_connected(next, 2);
  sync.on_depth(diff(300, 305), 3);
  CHECK(sync.on_snapshot(old_request, snap(302), 4).transitions.empty());
  CHECK(sync.state() == SyncState::Buffering);
  CHECK(sync.stats().responses_ignored == 1);
}

TEST_CASE("repeated failures back off, reach ERROR and retry slowly", "[sync][failure]") {
  SyncConfig config;
  config.max_failures = 4;
  BookSynchronizer sync(config);
  auto conn = connect_action(sync.start(0));

  conn = connect_action(sync.on_disconnected(conn, 0));  // failure 1: immediate
  CHECK(sync.on_disconnected(conn, 0).actions.empty());  // failure 2: 1 s
  CHECK(sync.on_tick(sec(1) - 1).actions.empty());
  conn = connect_action(sync.on_tick(sec(1)));
  CHECK(sync.on_disconnected(conn, sec(1)).actions.empty());  // failure 3: 2 s
  CHECK(sync.on_tick(sec(3) - 1).actions.empty());
  conn = connect_action(sync.on_tick(sec(3)));

  const auto step = sync.on_disconnected(conn, sec(3));  // failure 4
  CHECK(path(step) == std::vector{SyncState::Error});
  CHECK(step.actions.empty());
  CHECK(sync.on_depth(diff(1, 1), sec(4)).transitions.empty());
  CHECK(sync.on_tick(sec(63) - 1).actions.empty());
  conn = connect_action(sync.on_tick(sec(63)));
  CHECK(sync.state() == SyncState::Connecting);
  sync.on_connected(conn, sec(63));
  CHECK(sync.state() == SyncState::Buffering);
}

TEST_CASE("snapshot failures and timeouts are retried with backoff", "[sync][failure]") {
  BookSynchronizer sync;
  sync.on_connected(connect_action(sync.start(0)), 0);
  auto id = snapshot_action(sync.on_depth(diff(96, 100), 0)).request_id;
  id = snapshot_action(sync.on_snapshot_failed(id, 0)).request_id;  // immediate retry

  sync.on_depth(diff(101, 105), sec(9));
  CHECK(sync.on_tick(sec(10) - 1).actions.empty());
  CHECK(sync.on_tick(sec(10)).actions.empty());  // timed out; now backing off 1 s
  CHECK(sync.on_snapshot(id, snap(100), sec(10)).transitions.empty());  // too late
  CHECK(sync.on_depth(diff(106, 110), sec(10)).actions.empty());  // must not bypass backoff
  id = snapshot_action(sync.on_tick(sec(11))).request_id;
  sync.on_snapshot(id, snap(100), sec(11));
  CHECK(sync.state() == SyncState::Live);
}

TEST_CASE("an unusable snapshot is retried without losing the buffer", "[sync][failure]") {
  BookSynchronizer sync;
  sync.on_connected(connect_action(sync.start(0)), 0);
  auto id = snapshot_action(sync.on_depth(diff(96, 105), 0)).request_id;
  const auto step = sync.on_snapshot(id, snapshot(100, {level(50, 1)}, {level(40, 1)}), 1);
  CHECK(step.transitions.back().reason == Reason::SnapshotRejected);
  sync.on_snapshot(snapshot_action(step).request_id, snap(100), 2);
  CHECK(sync.state() == SyncState::Live);
}

TEST_CASE("the buffer is bounded", "[sync][failure]") {
  SyncConfig config;
  config.max_buffered = 3;
  BookSynchronizer sync(config);
  sync.on_connected(connect_action(sync.start(0)), 0);
  for (UpdateId i = 1; i <= 3; ++i) sync.on_depth(diff(i, i), 0);
  CHECK(sync.on_depth(diff(4, 4), 0).transitions[0].reason == Reason::BufferOverflow);
}

TEST_CASE("a connect attempt that never answers times out", "[sync][failure]") {
  BookSynchronizer sync;
  const auto conn = connect_action(sync.start(0));
  CHECK(sync.on_tick(sec(15) - 1).actions.empty());
  CHECK(connect_action(sync.on_tick(sec(15))) != conn);
}

TEST_CASE("time never runs backwards", "[sync]") {
  Fixture f;
  f.sync.on_tick(ms(1500));
  const auto step = f.sync.on_depth(diff(200, 200), ms(5));
  CHECK(step.transitions[0].at == ms(1500));
}

TEST_CASE("inconsistent configuration is refused", "[sync]") {
  SyncConfig config;
  config.reconnect_after = config.stale_after;
  CHECK_THROWS_AS(BookSynchronizer(config), std::invalid_argument);
}

namespace {
/// Refreshes every second so tests stay short.
SyncConfig refreshing() {
  SyncConfig config;
  config.refresh_interval = kSecond;
  return config;
}
}  // namespace

TEST_CASE("a refresh audits and extends a live book", "[sync][audit]") {
  Fixture f(refreshing());
  f.sync.on_depth(diff(111, 115, {level(98, 4)}), ms(900));
  const auto request = snapshot_action(f.sync.on_tick(ms(1050)));
  CHECK(request.refresh);
  CHECK(f.sync.valid());

  SECTION("an older snapshot is rolled forward through history") {
    f.sync.on_snapshot(request.request_id, snap(110), ms(1100));
    CHECK(f.sync.stats().refreshes_ok == 1);
    CHECK(f.sync.live_book()->last_update_id() == 115);
    CHECK(f.sync.live_book()->quantity_at(Side::Bid, PriceTicks{98}) == QtyLots{4});
  }
  SECTION("a newer snapshot waits for the stream") {
    f.sync.on_snapshot(
        request.request_id,
        snapshot(120, {level(99, 10), level(98, 4), level(97, 1)}, {level(101, 10)}), ms(1100));
    CHECK(f.sync.stats().refreshes_ok == 0);
    CHECK(f.sync.valid());
    f.sync.on_depth(diff(116, 121, {level(97, 1)}), ms(1200));
    CHECK(f.sync.stats().refreshes_ok == 1);
    CHECK(f.sync.live_book()->last_update_id() == 121);
  }
  SECTION("a disagreement invalidates the book") {
    const auto step = f.sync.on_snapshot(
        request.request_id, snapshot(115, {level(99, 77)}, {level(101, 10)}), ms(1100));
    CHECK(step.transitions[0].reason == Reason::AuditMismatch);
    CHECK_FALSE(f.sync.valid());
    CHECK(f.sync.stats().audit_mismatches == 1);
  }
  SECTION("a snapshot older than history is dropped, and the book stays LIVE") {
    f.sync.on_snapshot(request.request_id, snap(50), ms(1100));
    CHECK(f.sync.stats().refreshes_failed == 1);
    CHECK(f.sync.valid());
  }
  SECTION("a failed request leaves the book LIVE") {
    f.sync.on_snapshot_failed(request.request_id, ms(1100));
    CHECK(f.sync.stats().refreshes_failed == 1);
    CHECK(f.sync.valid());
  }
}

TEST_CASE("low coverage triggers an early refresh", "[sync][audit]") {
  SyncConfig config;
  config.min_refresh_spacing = kSecond;
  BookSynchronizer sync(config);
  sync.on_connected(connect_action(sync.start(0)), 0);
  const auto id = snapshot_action(sync.on_depth(diff(96, 101), 0)).request_id;
  // Both sides fill the limit; the bid edge is only 0.5 ticks from mid.
  sync.on_snapshot(id, snapshot(100, {level(1000, 1)}, {level(1001, 1)}, 1), 0);
  REQUIRE(sync.valid());
  CHECK(sync.on_tick(ms(900)).actions.empty());
  CHECK(snapshot_action(sync.on_tick(sec(1))).refresh);
}
