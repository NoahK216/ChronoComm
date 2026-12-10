// A singleton MPI communicator exercises the actual reduction/reporting path.
// Remote endpoints are virtual: this fixture tests reporting, not transport.
#include "report.hpp"
#include <algorithm>
#include <cassert>
#include <cstring>
#include <iostream>

int main(int argc, char **argv) {
  MPI_Init(&argc, &argv);
  Options opts;
  opts.csv = true; // CSV must work even without setting full programmatically.
  if (argc > 2) {
    opts.csv = false;
    opts.full = std::string(argv[2]) == "full";
  }
  opts.window = 2;
  if (argc > 1 && std::string(argv[1]) == "graph")
    opts.mode = TrafficMode::graph;
  else if (argc > 1 && std::string(argv[1]) == "star")
    opts.mode = TrafficMode::one_to_many;
  Pattern pattern;
  pattern.comm = MPI_COMM_SELF;
  pattern.connections = {{0, 0, 1}};
  if (opts.mode != TrafficMode::one_to_one)
    pattern.connections.push_back({1, 0, 2});
  pattern.outgoing = pattern.connections;
  const int nranks = opts.mode == TrafficMode::graph         ? 4
                     : opts.mode == TrafficMode::one_to_many ? 3
                                                             : 2;
  pattern.nodes.resize(nranks * MPI_MAX_PROCESSOR_NAME);
  const char *names[] = {"sender,quoted\"host", "receiver\nline", "receiver2",
                         "isolated"};
  for (int r = 0; r < nranks; ++r)
    std::strcpy(pattern.nodes.data() + r * MPI_MAX_PROCESSOR_NAME, names[r]);
  const bool pool = argc > 2 && std::string(argv[2]) == "pool";
  auto offsets = moments(pattern.outgoing.size(), 2);
  Measurements measured(pattern.outgoing.size(), opts.window, pool ? 3 : 2);
  constexpr double value = 1.2345678901234567;
  measured.posted.add_us(value);
  measured.posted.add_us(value);
  for (size_t c = 0; c < offsets.size(); ++c) {
    offsets[c].add_us(-value);
    offsets[c].add_us(-value);
    for (int i = 0; i < opts.window; ++i) {
      auto &completion = measured.completion[c * opts.window + i];
      if (pool) {
        const double samples[2][3] = {{1, 2, 100}, {10, 11, 12}};
        for (double sample : samples[c])
          completion.add_us(sample + i);
      } else {
        completion.add_us(value + c + i);
        completion.add_us(value + c + i);
      }
    }
  }
  if (opts.csv)
    write_csv_header(std::cout);
  for (int size : {64, 128})
    report_measurements(size, opts, pattern, offsets, measured, std::cout, 0,
                        nranks);
  MPI_Finalize();
}
