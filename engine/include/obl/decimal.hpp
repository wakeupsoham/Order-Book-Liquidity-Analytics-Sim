#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include "obl/result.hpp"
#include "obl/types.hpp"

namespace obl {

enum class DecimalError : std::uint8_t {
  Empty,
  Negative,
  BadCharacter,
  TooPrecise,  ///< has non-zero digits finer than the symbol's scale
  Overflow,
  BadScale,
};

inline constexpr int kMaxDecimals = 18;

/// Exact conversion of a plain decimal string to an integer count of
/// 10^-decimals. Accepts only digits with an optional ".digits" part: no sign,
/// exponent or whitespace. Trailing zeros beyond the scale are allowed.
Result<std::int64_t, DecimalError> parse_decimal(std::string_view text, int decimals);

/// Decimal places needed for an exchange increment: "0.01000000" -> 2.
Result<int, DecimalError> decimals_from_increment(std::string_view increment);

std::string format_decimal(std::int64_t value, int decimals);

/// Per-symbol scales, taken from the exchange's tick and step sizes.
struct InstrumentScale {
  int price_decimals{};
  int qty_decimals{};

  [[nodiscard]] Result<PriceTicks, DecimalError> price(std::string_view text) const;
  [[nodiscard]] Result<QtyLots, DecimalError> qty(std::string_view text) const;
};

}  // namespace obl
