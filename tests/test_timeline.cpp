#define main chronocomm_program_main
#include "chronocomm.cpp"
#undef main
#include <cassert>
#include <cstdint>

static void close(double actual, double expected) {
  assert(std::abs(actual - expected) < 1e-7);
}

int main() {
  const std::vector<ClockEdge> edges{{0, 1}, {1, 2}, {2, 3},
                                     {3, 0}, {0, 2}, {1, 0}};
  const auto stages = clock_stages(edges);
  std::set<int> visited;
  for (const auto &stage : stages) {
    std::set<int> endpoints;
    for (int i : stage) {
      assert(visited.insert(i).second);
      assert(endpoints.insert(edges[i].first).second);
      assert(endpoints.insert(edges[i].second).second);
    }
  }
  assert(visited.size() == edges.size());
  assert(stages[0].size() == 2); // Disjoint (0,1) and (2,3) run together.
  TimeLine directed{2, 10, .5};
  const auto inverted = reverse_clock(directed);
  close(inverted.offset_s, -2);
  close(inverted.timestamp_s, 12);
  close(inverted.rtt_s, .5);
  const auto restored = reverse_clock(inverted);
  close(restored.offset_s, directed.offset_s);
  close(restored.timestamp_s, directed.timestamp_s);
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

  // Every payload slot stays aligned even for an odd maximum message size.
  Pattern alignment_pattern;
  alignment_pattern.outgoing.resize(2);
  alignment_pattern.incoming.resize(2);
  Buffers aligned(alignment_pattern, 3, 17);
  assert(aligned.stride >= 17 && aligned.stride % payload_alignment() == 0);
  for (size_t slot = 0; slot < 6; ++slot) {
    assert(reinterpret_cast<std::uintptr_t>(aligned.send.data() +
                                            slot * aligned.stride) %
               payload_alignment() ==
           0);
    assert(reinterpret_cast<std::uintptr_t>(aligned.receive.data() +
                                            slot * aligned.stride) %
               payload_alignment() ==
           0);
  }

  // Two connections with opposite drift and two message indices. Large,
  // unequal clock origins expose interpolation on the wrong clock axis.
  std::vector<TimeLine> pre = {{100.01, 10, 1}, {-19.98, 20, 1}};
  std::vector<TimeLine> post = {{100.03, 30, 1}, {-19.96, 40, 1}};
  Measurements measured(2, 2, 2);
  record_measurements({{15, 15.001}, {25, 25.002}},
                      {15, 16, 25, 26, 25, 26, 35, 36}, pre, post, 2, measured);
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
    close(measured.completion[slot].mean(),
          (expected[slot][0] + expected[slot][1]) / 2);
    close(measured.completion[slot].median(),
          (expected[slot][0] + expected[slot][1]) / 2);
  }
  // Check MPI block counts before attempting a potentially huge allocation.
  Pattern pattern;
  Buffers buffers(pattern, 32, 1);
  rejected = false;
  try {
    buffers.prepare_timestamps(pattern, 32, std::numeric_limits<int>::max());
  } catch (const std::runtime_error &) {
    rejected = true;
  }
  assert(rejected);

  Measurements empty(0, 2, 2);
  record_measurements({}, {}, {}, {}, 2, empty);
  assert(empty.posted.count == 0);
  std::cout << "TimeLine minimum RTT and drift correction tests passed\n";
}
