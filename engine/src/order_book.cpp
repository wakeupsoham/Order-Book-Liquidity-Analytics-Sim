#include "obl/order_book.hpp"

#include <algorithm>
#include <stdexcept>

namespace obl {
namespace {

std::optional<BookError> check_level(const Level& level) noexcept {
  if (level.price.v <= 0 || level.price.v > kMaxPriceTicks) return BookError::PriceOutOfRange;
  if (level.qty.v < 0) return BookError::NegativeQuantity;
  if (level.qty.v > kMaxQtyLots) return BookError::QuantityTooLarge;
  return std::nullopt;
}

std::optional<BookError> check_levels(const std::vector<Level>& levels) noexcept {
  for (const Level& level : levels) {
    if (const auto error = check_level(level)) return error;
  }
  return std::nullopt;
}

template <class Book>
std::optional<BookError> load_side(Book& book, const std::vector<Level>& levels) {
  if (levels.size() > kMaxLevelsPerSide) return BookError::TooManyLevels;
  for (const Level& level : levels) {
    if (const auto error = check_level(level)) return error;
    if (level.qty.v == 0) return BookError::ZeroQuantityInSnapshot;
    // Snapshots arrive best-first, which is this map's order, so end() is an
    // exact hint. A wrong hint costs time, not correctness.
    const auto before = book.size();
    book.emplace_hint(book.end(), level.price, level.qty);
    if (book.size() == before) return BookError::DuplicateSnapshotLevel;
  }
  return std::nullopt;
}

template <class Book>
void apply_side(Book& book, const std::vector<Level>& levels) {
  for (const Level& level : levels) {
    if (level.qty.v == 0) {
      book.erase(level.price);  // erasing an unknown level is normal, not an error
    } else {
      book.insert_or_assign(level.price, level.qty);
    }
  }
}

template <class Book>
std::vector<Level> take_top(const Book& book, std::size_t n) {
  std::vector<Level> out;
  out.reserve(std::min(n, book.size()));
  for (auto it = book.begin(); it != book.end() && out.size() < n; ++it) {
    out.push_back({it->first, it->second});
  }
  return out;
}

template <class Book, class Bucket>
std::vector<Level> take_buckets(const Book& book, std::size_t n, Bucket bucket_of) {
  std::vector<Level> out;
  for (const auto& [price, qty] : book) {
    const PriceTicks bucket = bucket_of(price);
    if (out.empty() || out.back().price != bucket) {
      if (out.size() == n) break;
      out.push_back({bucket, QtyLots{0}});
    }
    out.back().qty.v += qty.v;
  }
  return out;
}

template <class Book>
DepthSum sum_to(const Book& book, PriceTicks limit) noexcept {
  DepthSum sum;
  const auto beyond = book.key_comp();
  for (const auto& [price, qty] : book) {
    if (beyond(limit, price)) break;
    sum.qty.v += qty.v;
    ++sum.levels;
  }
  return sum;
}

template <class Book>
void compare_side(const Book& a, const Book& b, const KnownRange& range, BookComparison& out) {
  const auto before = a.key_comp();
  auto ia = a.begin();
  auto ib = b.begin();
  while (ia != a.end() || ib != b.end()) {
    const bool only_a = ib == b.end() || (ia != a.end() && before(ia->first, ib->first));
    const bool only_b = !only_a && (ia == a.end() || before(ib->first, ia->first));
    const PriceTicks price = only_b ? ib->first : ia->first;
    const bool equal = !only_a && !only_b && ia->second == ib->second;
    if (range.contains(price)) {
      ++out.compared;
      if (!equal) ++out.mismatched;
    }
    if (!only_b) ++ia;
    if (!only_a) ++ib;
  }
}

class Fnv1a {
 public:
  void add(std::uint64_t word) noexcept {
    for (int shift = 0; shift < 64; shift += 8) {
      hash_ = (hash_ ^ ((word >> shift) & 0xffU)) * 0x100000001b3ULL;
    }
  }
  template <class Book>
  void add_side(const Book& book) noexcept {
    add(book.size());
    for (const auto& [price, qty] : book) {
      add(static_cast<std::uint64_t>(price.v));
      add(static_cast<std::uint64_t>(qty.v));
    }
  }
  [[nodiscard]] std::uint64_t value() const noexcept { return hash_; }

 private:
  std::uint64_t hash_ = 0xcbf29ce484222325ULL;
};

}  // namespace

std::string_view to_string(BookError error) noexcept {
  switch (error) {
    case BookError::NotInitialized: return "NOT_INITIALIZED";
    case BookError::MalformedIdRange: return "MALFORMED_ID_RANGE";
    case BookError::PriceOutOfRange: return "PRICE_OUT_OF_RANGE";
    case BookError::NegativeQuantity: return "NEGATIVE_QUANTITY";
    case BookError::QuantityTooLarge: return "QUANTITY_TOO_LARGE";
    case BookError::ZeroQuantityInSnapshot: return "ZERO_QUANTITY_IN_SNAPSHOT";
    case BookError::DuplicateSnapshotLevel: return "DUPLICATE_SNAPSHOT_LEVEL";
    case BookError::TooManyLevels: return "TOO_MANY_LEVELS";
    case BookError::SequenceGap: return "SEQUENCE_GAP";
    case BookError::LockedOrCrossed: return "LOCKED_OR_CROSSED";
  }
  return "UNKNOWN";
}

bool KnownRange::contains(PriceTicks price) const noexcept {
  return (!floor || price >= *floor) && (!ceiling || price <= *ceiling);
}

KnownRange KnownRange::intersect(const KnownRange& other) const noexcept {
  KnownRange out = *this;
  if (other.floor && (!out.floor || *other.floor > *out.floor)) out.floor = other.floor;
  if (other.ceiling && (!out.ceiling || *other.ceiling < *out.ceiling)) out.ceiling = other.ceiling;
  return out;
}

void OrderBook::reset() noexcept {
  bids_.clear();
  asks_.clear();
  last_update_id_ = 0;
  known_range_ = {};
  valid_ = false;
  last_error_.reset();
}

Err<BookError> OrderBook::fail(BookError error) noexcept {
  reset();
  last_error_ = error;
  return Err{error};
}

Result<void, BookError> OrderBook::load_snapshot(const DepthSnapshot& snapshot) {
  reset();
  if (const auto error = load_side(bids_, snapshot.bids)) return fail(*error);
  if (const auto error = load_side(asks_, snapshot.asks)) return fail(*error);
  if (!bids_.empty() && !asks_.empty() && bids_.begin()->first >= asks_.begin()->first) {
    return fail(BookError::LockedOrCrossed);
  }

  if (!bids_.empty() && bids_.size() >= snapshot.limit) known_range_.floor = bids_.rbegin()->first;
  if (!asks_.empty() && asks_.size() >= snapshot.limit) {
    known_range_.ceiling = asks_.rbegin()->first;
  }
  last_update_id_ = snapshot.last_update_id;
  valid_ = true;
  return {};
}

Result<ApplyOutcome, BookError> OrderBook::apply(const DepthDiff& diff) {
  if (!valid_) return Err{BookError::NotInitialized};  // keep the original last_error_
  if (diff.first_id > diff.last_id) return fail(BookError::MalformedIdRange);
  if (diff.last_id <= last_update_id_) return ApplyOutcome::IgnoredOld;
  // last_update_id_ < last_id here, so the +1 cannot wrap.
  if (diff.first_id > last_update_id_ + 1) return fail(BookError::SequenceGap);
  if (const auto error = check_levels(diff.bids)) return fail(*error);
  if (const auto error = check_levels(diff.asks)) return fail(*error);

  apply_side(bids_, diff.bids);
  apply_side(asks_, diff.asks);
  if (bids_.size() > kMaxLevelsPerSide || asks_.size() > kMaxLevelsPerSide) {
    return fail(BookError::TooManyLevels);
  }
  // Checked only after the whole event: intermediate states are not real books.
  if (!bids_.empty() && !asks_.empty() && bids_.begin()->first >= asks_.begin()->first) {
    return fail(BookError::LockedOrCrossed);
  }
  last_update_id_ = diff.last_id;
  return ApplyOutcome::Applied;
}

std::optional<Level> OrderBook::best_bid() const noexcept {
  if (bids_.empty()) return std::nullopt;
  return Level{bids_.begin()->first, bids_.begin()->second};
}

std::optional<Level> OrderBook::best_ask() const noexcept {
  if (asks_.empty()) return std::nullopt;
  return Level{asks_.begin()->first, asks_.begin()->second};
}

std::optional<double> OrderBook::mid_ticks() const noexcept {
  if (bids_.empty() || asks_.empty()) return std::nullopt;
  // The integer sum is at most 2e15, which a double represents exactly.
  return static_cast<double>(bids_.begin()->first.v + asks_.begin()->first.v) / 2.0;
}

std::optional<PriceTicks> OrderBook::spread() const noexcept {
  if (bids_.empty() || asks_.empty()) return std::nullopt;
  return PriceTicks{asks_.begin()->first.v - bids_.begin()->first.v};
}

std::optional<double> OrderBook::spread_bps() const noexcept {
  const auto mid = mid_ticks();
  if (!mid) return std::nullopt;
  return static_cast<double>(spread()->v) / *mid * 10'000.0;
}

QtyLots OrderBook::quantity_at(Side side, PriceTicks price) const noexcept {
  const auto find = [price](const auto& book) {
    const auto it = book.find(price);
    return it == book.end() ? QtyLots{0} : it->second;
  };
  return side == Side::Bid ? find(bids_) : find(asks_);
}

std::size_t OrderBook::level_count(Side side) const noexcept {
  return side == Side::Bid ? bids_.size() : asks_.size();
}

std::vector<Level> OrderBook::top(Side side, std::size_t n) const {
  return side == Side::Bid ? take_top(bids_, n) : take_top(asks_, n);
}

std::vector<Level> OrderBook::aggregate(Side side, PriceTicks width, std::size_t n) const {
  if (width.v <= 0 || width.v > kMaxPriceTicks) {
    throw std::invalid_argument("OrderBook::aggregate: width out of range");
  }
  const std::int64_t w = width.v;
  if (side == Side::Bid) {
    return take_buckets(bids_, n, [w](PriceTicks p) { return PriceTicks{p.v / w * w}; });
  }
  return take_buckets(asks_, n, [w](PriceTicks p) { return PriceTicks{(p.v + w - 1) / w * w}; });
}

DepthSum OrderBook::depth_to_price(Side side, PriceTicks limit) const noexcept {
  DepthSum sum = side == Side::Bid ? sum_to(bids_, limit) : sum_to(asks_, limit);
  sum.complete = valid_ && known_range_.contains(limit);
  return sum;
}

std::optional<double> OrderBook::coverage_bps() const noexcept {
  const auto mid = mid_ticks();
  if (!mid || (!known_range_.floor && !known_range_.ceiling)) return std::nullopt;
  double ticks = std::numeric_limits<double>::infinity();
  if (known_range_.floor) ticks = std::min(ticks, *mid - static_cast<double>(known_range_.floor->v));
  if (known_range_.ceiling) {
    ticks = std::min(ticks, static_cast<double>(known_range_.ceiling->v) - *mid);
  }
  return ticks / *mid * 10'000.0;
}

std::uint64_t OrderBook::digest() const noexcept {
  Fnv1a hash;
  hash.add(valid_ ? 1 : 0);
  hash.add(last_update_id_);
  hash.add_side(bids_);
  hash.add_side(asks_);
  return hash.value();
}

BookComparison OrderBook::compare(const OrderBook& a, const OrderBook& b) {
  const KnownRange range = a.known_range_.intersect(b.known_range_);
  BookComparison out;
  compare_side(a.bids_, b.bids_, range, out);
  compare_side(a.asks_, b.asks_, range, out);
  return out;
}

}  // namespace obl
