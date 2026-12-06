#pragma once

#include <algorithm>
#include <cmath>
#include <vector>

// Retain corrected samples for exact median reporting. Reserve storage before
// measurement; selection reorders the samples in place during reporting.
struct Moment {
  explicit Moment(int samples) { samples_us.reserve(samples); }
  Moment(const Moment &) = delete;
  Moment &operator=(const Moment &) = delete;
  Moment(Moment &&) = default;
  Moment &operator=(Moment &&) = default;

  double sum = 0;
  double sum_sq = 0;
  double count = 0;
  mutable std::vector<double> samples_us;

  void add_us(double value) {
    samples_us.push_back(value);
    sum += value;
    sum_sq += value * value;
    count += 1;
  }

  template <class Transform> void transform_us(Transform transform) {
    sum = sum_sq = 0;
    for (size_t i = 0; i < samples_us.size(); ++i) {
      double &value = samples_us[i];
      value = transform(value, i);
      sum += value;
      sum_sq += value * value;
    }
  }

  double mean() const { return count ? sum / count : 0; }
  double median() const {
    if (samples_us.empty())
      return 0;
    auto middle = samples_us.begin() + samples_us.size() / 2;
    std::nth_element(samples_us.begin(), middle, samples_us.end());
    return samples_us.size() % 2
               ? *middle
               : 0.5 * *middle +
                     0.5 * *std::max_element(samples_us.begin(), middle);
  }
  double stddev() const {
    return count > 1 ? std::sqrt(std::max(0.0, (sum_sq - sum * sum / count) /
                                                   (count - 1)))
                     : 0;
  }
};
