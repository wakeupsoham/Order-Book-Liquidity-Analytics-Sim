#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <limits>
#include <optional>
#include <vector>

#include "obl/types.hpp"

namespace obl {

__extension__ typedef __int128 Int128;

[[nodiscard]] constexpr std::int64_t saturate(Int128 value) noexcept {
  constexpr auto kMax = std::numeric_limits<std::int64_t>::max();
  constexpr auto kMin = std::numeric_limits<std::int64_t>::min();
  return value > kMax ? kMax : value < kMin ? kMin : static_cast<std::int64_t>(value);
}

/// Mean and standard deviation of samples in the last `window`, i.e. those with
/// time in (now - window, now]. O(1) amortized per sample.
///
/// Uses Welford's method in both directions. Removing samples slowly loses
/// precision, so everything is recomputed once per window's worth of removals.
/// Until then, an outlier k standard deviations out can leave a relative error
/// in the variance of about k^2 * 1e-16.
class RollingMoments {
 public:
  explicit RollingMoments(MonoNs window) : window_(window) {}

  void push(MonoNs now, double x) {
    expire(now);
    samples_.push_back({now, x});
    const double before = x - mean_;
    mean_ += before / static_cast<double>(samples_.size());
    m2_ += before * (x - mean_);
  }

  void expire(MonoNs now) {
    while (!samples_.empty() && samples_.front().at <= now - window_) {
      const double x = samples_.front().x;
      samples_.pop_front();
      if (samples_.empty() || ++removed_ >= samples_.size()) {
        recompute();
        continue;
      }
      const double after = x - mean_;
      mean_ -= after / static_cast<double>(samples_.size());
      m2_ -= after * (x - mean_);
    }
  }

  [[nodiscard]] std::size_t count() const noexcept { return samples_.size(); }
  [[nodiscard]] double sum() const noexcept { return mean_ * static_cast<double>(count()); }
  [[nodiscard]] std::optional<double> mean() const noexcept {
    if (samples_.empty()) return std::nullopt;
    return mean_;
  }
  /// Sample standard deviation; needs two samples.
  [[nodiscard]] std::optional<double> stddev() const noexcept {
    if (samples_.size() < 2) return std::nullopt;
    return std::sqrt(std::max(0.0, m2_) / static_cast<double>(samples_.size() - 1));
  }

 private:
  struct Sample {
    MonoNs at;
    double x;
  };

  void recompute() noexcept {
    removed_ = 0;
    mean_ = 0.0;
    m2_ = 0.0;
    double n = 0.0;
    for (const Sample& s : samples_) {
      n += 1.0;
      const double before = s.x - mean_;
      mean_ += before / n;
      m2_ += before * (s.x - mean_);
    }
  }

  MonoNs window_;
  std::deque<Sample> samples_;
  double mean_{};
  double m2_{};
  std::size_t removed_{};
};

/// Quantiles of positive integers over the most recent `slots` batches.
///
/// Values are counted in logarithmic bins with 16 steps per power of two, so a
/// quantile is at most 6.25% above the true value and never below it. Integer
/// arithmetic only, so results are identical on every machine.
class RollingQuantile {
 public:
  explicit RollingQuantile(std::size_t slots) : max_slots_(slots) {}

  void push(const std::vector<std::int64_t>& batch) {
    std::vector<std::uint16_t>& slot = slots_.emplace_back();
    slot.reserve(batch.size());
    for (const std::int64_t value : batch) {
      const auto bin = static_cast<std::uint16_t>(bin_of(value));
      slot.push_back(bin);
      ++counts_[bin];
    }
    total_ += slot.size();
    if (slots_.size() > max_slots_) {
      for (const std::uint16_t bin : slots_.front()) --counts_[bin];
      total_ -= slots_.front().size();
      slots_.pop_front();
    }
  }

  [[nodiscard]] std::size_t slots() const noexcept { return slots_.size(); }

  /// Smallest bin edge that at least a fraction `q` of values do not exceed.
  [[nodiscard]] std::optional<std::int64_t> quantile(double q) const noexcept {
    if (total_ == 0) return std::nullopt;
    const auto rank = static_cast<std::size_t>(std::ceil(q * static_cast<double>(total_)));
    std::size_t seen = 0;
    for (std::size_t bin = 0; bin < kBins; ++bin) {
      seen += counts_[bin];
      if (seen >= std::max<std::size_t>(rank, 1)) return upper_edge(bin);
    }
    return std::nullopt;  // unreachable: the counts add up to total_
  }

  [[nodiscard]] static std::size_t bin_of(std::int64_t value) noexcept {
    const auto v = static_cast<std::uint64_t>(std::max<std::int64_t>(value, 0));
    if (v < 16) return static_cast<std::size_t>(v);
    const int shift = std::bit_width(v) - 5;
    return static_cast<std::size_t>(shift + 1) * 16 + static_cast<std::size_t>((v >> shift) & 15U);
  }
  [[nodiscard]] static std::int64_t upper_edge(std::size_t bin) noexcept {
    if (bin < 16) return static_cast<std::int64_t>(bin);
    const auto shift = static_cast<unsigned>(bin / 16 - 1);
    const std::uint64_t next = static_cast<std::uint64_t>(16 + bin % 16 + 1) << shift;
    return static_cast<std::int64_t>(next - 1);
  }

 private:
  static constexpr std::size_t kBins = 60 * 16;

  std::size_t max_slots_;
  std::deque<std::vector<std::uint16_t>> slots_;
  std::array<std::uint32_t, kBins> counts_{};
  std::size_t total_{};
};

}  // namespace obl
