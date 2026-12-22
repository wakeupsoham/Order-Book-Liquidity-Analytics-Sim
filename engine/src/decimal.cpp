#include "obl/decimal.hpp"

#include <algorithm>
#include <limits>

namespace obl {
namespace {

constexpr bool is_digit(char c) noexcept { return c >= '0' && c <= '9'; }

/// value = value * 10 + digit, or false if it would overflow.
constexpr bool push_digit(std::int64_t& value, int digit) noexcept {
  constexpr auto kMax = std::numeric_limits<std::int64_t>::max();
  if (value > (kMax - digit) / 10) return false;
  value = value * 10 + digit;
  return true;
}

}  // namespace

Result<std::int64_t, DecimalError> parse_decimal(std::string_view text, int decimals) {
  if (decimals < 0 || decimals > kMaxDecimals) return Err{DecimalError::BadScale};
  if (text.empty()) return Err{DecimalError::Empty};
  if (text.front() == '-') return Err{DecimalError::Negative};

  const auto dot = text.find('.');
  const std::string_view whole = text.substr(0, dot);
  const std::string_view frac =
      dot == std::string_view::npos ? std::string_view{} : text.substr(dot + 1);
  if (whole.empty() || (dot != std::string_view::npos && frac.empty()) ||
      !std::ranges::all_of(whole, is_digit) || !std::ranges::all_of(frac, is_digit)) {
    return Err{DecimalError::BadCharacter};
  }

  const auto scale = static_cast<std::size_t>(decimals);
  if (frac.size() > scale &&
      !std::ranges::all_of(frac.substr(scale), [](char c) { return c == '0'; })) {
    return Err{DecimalError::TooPrecise};
  }

  std::int64_t value = 0;
  for (const char c : whole) {
    if (!push_digit(value, c - '0')) return Err{DecimalError::Overflow};
  }
  for (std::size_t i = 0; i < scale; ++i) {
    if (!push_digit(value, i < frac.size() ? frac[i] - '0' : 0)) {
      return Err{DecimalError::Overflow};
    }
  }
  return value;
}

Result<int, DecimalError> decimals_from_increment(std::string_view increment) {
  const auto dot = increment.find('.');
  const std::string_view frac =
      dot == std::string_view::npos ? std::string_view{} : increment.substr(dot + 1);
  const auto last = frac.find_last_not_of('0');
  const std::size_t places = last == std::string_view::npos ? 0 : last + 1;
  if (places > static_cast<std::size_t>(kMaxDecimals)) return Err{DecimalError::BadScale};

  // Reuse the parser for grammar checking; a zero increment is meaningless.
  const auto parsed = parse_decimal(increment, static_cast<int>(places));
  if (!parsed) return Err{parsed.error()};
  if (parsed.value() == 0) return Err{DecimalError::BadScale};
  return static_cast<int>(places);
}

std::string format_decimal(std::int64_t value, int decimals) {
  if (decimals < 0 || decimals > kMaxDecimals) {
    throw std::invalid_argument("format_decimal: decimals out of range");
  }
  const bool negative = value < 0;
  auto magnitude = static_cast<std::uint64_t>(value);
  if (negative) magnitude = ~magnitude + 1;  // well defined even for INT64_MIN

  std::string digits = std::to_string(magnitude);
  const auto scale = static_cast<std::size_t>(decimals);
  if (digits.size() <= scale) digits.insert(0, scale + 1 - digits.size(), '0');
  if (scale > 0) digits.insert(digits.size() - scale, 1, '.');
  if (negative) digits.insert(0, 1, '-');
  return digits;
}

Result<PriceTicks, DecimalError> InstrumentScale::price(std::string_view text) const {
  const auto parsed = parse_decimal(text, price_decimals);
  if (!parsed) return Err{parsed.error()};
  return PriceTicks{parsed.value()};
}

Result<QtyLots, DecimalError> InstrumentScale::qty(std::string_view text) const {
  const auto parsed = parse_decimal(text, qty_decimals);
  if (!parsed) return Err{parsed.error()};
  return QtyLots{parsed.value()};
}

}  // namespace obl
