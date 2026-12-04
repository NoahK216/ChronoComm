#ifndef WINDOWBENCH_MOMENT_H
#define WINDOWBENCH_MOMENT_H

#include "running_median.h"
#include <algorithm>
#include <cmath>
#include <memory>
#include <new>

struct MedianDeleter {
  void operator()(RunningMedian median) const {
    running_median_destroy(median);
  }
};

// Reserve enough samples for the entire event before measurement begins:
// add_us must be called at most `samples` times to keep all statistics aligned.
// Move-only ownership prevents accidental copies of the median storage.
struct Moment {
  explicit Moment(int samples) : running_median(running_median_create(samples)) {
    if (!running_median) {
      throw std::bad_alloc();
    }
  }

  double t_end = 0.0;
  double t_len = 0.0;
  double sum = 0.0;
  double sum_sq = 0.0;
  double count = 0.0;
  std::unique_ptr<RunningMedianState, MedianDeleter> running_median;

  void measure_end(double time_end) { t_end = time_end; }

  void normalize_on_start(double time_start) {
    t_len = (t_end - time_start) * 1e6;
    add_us(t_len);
  }

  void add_us(double time_us) {
    sum += time_us;
    sum_sq += time_us * time_us;
    count += 1.0;
    running_median_insert(running_median.get(), time_us);
  }

  double mean() const { return count ? sum / count : 0.0; }
  double median() const { return get_running_median(running_median.get()); }
  double stddev() const {
    return count > 1.0
               ? std::sqrt(std::max(0.0, (sum_sq - sum * sum / count) /
                                            (count - 1.0)))
               : 0.0;
  }
};

#endif /* WINDOWBENCH_MOMENT_H */
