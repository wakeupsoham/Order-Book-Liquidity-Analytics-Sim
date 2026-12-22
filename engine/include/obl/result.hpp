#pragma once

#include <optional>
#include <stdexcept>
#include <utility>
#include <variant>

namespace obl {

/// Wraps an error so that Result<T, E> construction is never ambiguous.
template <class E>
struct Err {
  E error;
};
template <class E>
Err(E) -> Err<E>;

/// Minimal stand-in for std::expected, which is C++23. Reading the wrong
/// alternative is a programming error and throws std::logic_error.
template <class T, class E>
class [[nodiscard]] Result {
 public:
  Result(T value) : data_(std::in_place_index<0>, std::move(value)) {}
  Result(Err<E> err) : data_(std::in_place_index<1>, std::move(err.error)) {}

  [[nodiscard]] bool ok() const noexcept { return data_.index() == 0; }
  explicit operator bool() const noexcept { return ok(); }

  [[nodiscard]] const T& value() const {
    if (!ok()) throw std::logic_error("Result::value() called on an error");
    return *std::get_if<0>(&data_);
  }
  [[nodiscard]] const E& error() const {
    if (ok()) throw std::logic_error("Result::error() called on a value");
    return *std::get_if<1>(&data_);
  }

 private:
  std::variant<T, E> data_;
};

template <class E>
class [[nodiscard]] Result<void, E> {
 public:
  Result() = default;
  Result(Err<E> err) : error_(std::move(err.error)) {}

  [[nodiscard]] bool ok() const noexcept { return !error_.has_value(); }
  explicit operator bool() const noexcept { return ok(); }

  [[nodiscard]] const E& error() const {
    if (ok()) throw std::logic_error("Result::error() called on success");
    return *error_;
  }

 private:
  std::optional<E> error_;
};

}  // namespace obl
