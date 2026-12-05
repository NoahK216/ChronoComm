#define main chronocomm_program_main
#include "chronocomm.cpp"
#undef main
#include <cassert>

static void close(double actual, double expected) {
  assert(std::abs(actual - expected) < 1e-7);
}

int main() {
  TimeLine best;
  best.observe(10, 9, 12); // RTT 2, midpoint 11, offset +2.
  close(best.offset_s, 2);
  close(best.timestamp_s, 9);
  best.observe(20, 19, 21); // Faster exchange replaces the whole anchor.
  close(best.rtt_s, 1);
  close(best.offset_s, 1.5);
  close(best.timestamp_s, 19);
  best.observe(30, 40, 33); // Worse RTT must not replace timestamp or offset.
  best.observe(30, 40, 31); // Ties keep the original minimum tuple.
  close(best.timestamp_s, 19);
  close(best.offset_s, 1.5);
  TimeLine fresh;
  fresh.observe(30, 28, 33); // New round accepts a larger RTT.
  close(fresh.rtt_s, 3);
  close(fresh.timestamp_s, 28);

  TimeLine before{0.01, 10, 1}, after{0.03, 30, 2};
  close(before.offset_at(after, 10), 0.01);
  close(before.offset_at(after, 20), 0.02);
  close(before.offset_at(after, 30), 0.03);
  bool rejected = false;
  try {
    before.offset_at(before, 20);
  } catch (const std::runtime_error &) {
    rejected = true;
  }
  assert(rejected);

  // Two connections with opposite drift and two message indices. Large,
  // unequal clock origins expose interpolation on the wrong clock axis.
  std::vector<TimeLine> pre = {{100.01, 10, 1}, {-19.98, 20, 1}};
  std::vector<TimeLine> post = {{100.03, 30, 1}, {-19.96, 40, 1}};
  Measurements measured(2, 2, 2);
  record_measurements({15, 15.001}, {15, 16, 25, 26}, pre, 2, measured);
  record_measurements({25, 25.002}, {25, 26, 35, 36}, pre, 2, measured);
  const auto *storage = measured.completion[0].samples_us.data();
  const auto capacity = measured.completion[0].samples_us.capacity();
  correct_measurements(pre, post, 2, measured);
  assert(storage == measured.completion[0].samples_us.data());
  assert(capacity == measured.completion[0].samples_us.capacity());
  assert(measured.starts_s.size() == 2);
  close(measured.posted.median(), 1500);
  const double expected[4][2] = {{100.015e6, 100.025e6},
                                 {101.016e6, 101.026e6},
                                 {-9.975e6, -9.965e6},
                                 {-8.974e6, -8.964e6}};
  for (size_t slot = 0; slot < 4; ++slot) {
    assert(measured.completion[slot].count == 2);
    const auto *values = measured.completion[slot].samples_us.data();
    close(values[0], expected[slot][0]);
    close(values[1], expected[slot][1]);
    close(measured.completion[slot].mean(), (expected[slot][0] + expected[slot][1]) / 2);
    close(measured.completion[slot].median(), (expected[slot][0] + expected[slot][1]) / 2);
  }
  Measurements empty(0, 2, 2);
  record_measurements({0, 0}, {}, {}, 2, empty);
  correct_measurements({}, {}, 2, empty);
  assert(empty.starts_s.empty());
  assert(empty.posted.count == 0);
  std::cout << "TimeLine minimum RTT and drift correction tests passed\n";
}
