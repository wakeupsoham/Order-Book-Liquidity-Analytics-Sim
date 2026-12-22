#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <limits>
#include <random>
#include <string>

#include "obl/decimal.hpp"

using namespace obl;

TEST_CASE("parse_decimal converts exactly", "[decimal]") {
  CHECK(parse_decimal("45377.55000000", 2).value() == 4'537'755);
  CHECK(parse_decimal("0.00024000", 5).value() == 24);
  CHECK(parse_decimal("7", 2).value() == 700);
  CHECK(parse_decimal("0.1", 8).value() == 10'000'000);
  CHECK(parse_decimal("0", 0).value() == 0);
  CHECK(parse_decimal("0007.10", 1).value() == 71);
  // A double cannot hold this value exactly.
  CHECK(parse_decimal("90071992547.40993", 5).value() == 9'007'199'254'740'993);
}

TEST_CASE("parse_decimal rejects anything it cannot represent", "[decimal]") {
  const auto error = [](std::string_view text, int decimals) {
    return parse_decimal(text, decimals).error();
  };
  CHECK(error("", 2) == DecimalError::Empty);
  CHECK(error("-1.0", 2) == DecimalError::Negative);
  CHECK(error("0.001", 2) == DecimalError::TooPrecise);
  CHECK(error("1", -1) == DecimalError::BadScale);
  CHECK(error("1", 19) == DecimalError::BadScale);
  for (const char* bad : {".", "1.", ".5", "1.2.3", "+1", " 1", "1 ", "1e5", "NaN", "inf", "1,0",
                          "0x10"}) {
    INFO("input: '" << bad << "'");
    CHECK(error(bad, 2) == DecimalError::BadCharacter);
  }
  CHECK(error(std::string_view("1\0", 2), 2) == DecimalError::BadCharacter);
}

TEST_CASE("parse_decimal detects overflow at the exact boundary", "[decimal]") {
  CHECK(parse_decimal("9223372036854775807", 0).value() ==
        std::numeric_limits<std::int64_t>::max());
  CHECK(parse_decimal("9223372036854775808", 0).error() == DecimalError::Overflow);
  CHECK(parse_decimal("92233720368547758.07", 2).ok());
  CHECK(parse_decimal("92233720368547758.08", 2).error() == DecimalError::Overflow);
  CHECK(parse_decimal(std::string(500, '9'), 0).error() == DecimalError::Overflow);
}

TEST_CASE("decimals_from_increment reads exchange tick sizes", "[decimal]") {
  CHECK(decimals_from_increment("0.01000000").value() == 2);
  CHECK(decimals_from_increment("0.00001000").value() == 5);
  CHECK(decimals_from_increment("1.00000000").value() == 0);
  CHECK(decimals_from_increment("10").value() == 0);
  CHECK(decimals_from_increment("0.05").value() == 2);
  CHECK_FALSE(decimals_from_increment("0.00000000").ok());
  CHECK_FALSE(decimals_from_increment("").ok());
  CHECK_FALSE(decimals_from_increment("abc").ok());
}

TEST_CASE("format and parse are inverse", "[decimal][property]") {
  CHECK(format_decimal(4'537'755, 2) == "45377.55");
  CHECK(format_decimal(5, 2) == "0.05");
  CHECK(format_decimal(-5, 2) == "-0.05");
  CHECK(format_decimal(std::numeric_limits<std::int64_t>::min(), 0) == "-9223372036854775808");

  std::mt19937_64 rng(20261222);
  for (int i = 0; i < 100'000; ++i) {
    const auto value = static_cast<std::int64_t>(rng() >> (1 + rng() % 62));
    const int decimals = static_cast<int>(rng() % 19);
    const auto parsed = parse_decimal(format_decimal(value, decimals), decimals);
    if (!parsed.ok() || parsed.value() != value) {
      FAIL("round trip failed for " << value << " at " << decimals << " decimals");
    }
  }
}

TEST_CASE("parse_decimal survives random bytes", "[decimal][property]") {
  std::mt19937_64 rng(7);
  const std::string alphabet = "0123456789.-+eE \t\0x";
  int accepted = 0;
  for (int i = 0; i < 200'000; ++i) {
    std::string text;
    for (auto n = rng() % 24; n > 0; --n) {
      text += rng() % 4 == 0 ? static_cast<char>(rng() & 0xff) : alphabet[rng() % alphabet.size()];
    }
    const auto parsed = parse_decimal(text, static_cast<int>(rng() % 9));
    if (parsed.ok()) {
      ++accepted;
      // Whatever is accepted must be non-negative and purely numeric.
      if (parsed.value() < 0 || text.find_first_not_of("0123456789.") != std::string::npos) {
        FAIL("wrongly accepted '" << text << "'");
      }
    }
  }
  CHECK(accepted > 0);
}
