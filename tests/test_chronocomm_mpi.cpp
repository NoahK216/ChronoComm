// Exercise the actual iteration/reporting code. Placement is intentionally
// simulated here so request routing can also be checked on a single host.
#define main chronocomm_program_main
#include "chronocomm.cpp"
#undef main
#include <cassert>
#include <sstream>

int main(int argc, char **argv) {
  MPI_Init(&argc, &argv);
  int rank = 0, nranks = 0;
  MPI_Comm_rank(MPI_COMM_WORLD, &rank);
  MPI_Comm_size(MPI_COMM_WORLD, &nranks);
  if (nranks != 3 && (nranks < 2 || nranks % 2))
    MPI_Abort(MPI_COMM_WORLD, 2);
  // Cycles exercise ranks with both incoming and outgoing payloads. Distinct
  // payloads detect incorrect edge tags, stride, message index or feedback.
  for (int window : {1, 3, 32}) {
    Options opts;
    opts.mode = TrafficMode::graph;
    opts.window = window;
    Pattern pattern;
    pattern.comm = MPI_COMM_WORLD;
    for (int src = 0; src < nranks; ++src)
      pattern.connections.push_back({src, src, (src + 1) % nranks});
    if (nranks > 2)
      pattern.connections.push_back({nranks, 0, 2});
    for (const auto &edge : pattern.connections) {
      if (edge.sender == rank)
        pattern.outgoing.push_back(edge);
      if (edge.receiver == rank)
        pattern.incoming.push_back(edge);
    }
    Buffers buffers(pattern, window, 17);
    Measurements measured(pattern.outgoing.size(), window, 2);
    buffers.prepare_timestamps(pattern, window, 2);
    std::vector<IterationTimes> times(2);
    for (int round = 0; round < 2; ++round) {
      for (size_t c = 0; c < pattern.outgoing.size(); ++c)
        for (int i = 0; i < window; ++i) {
          const char value = static_cast<char>(1 + pattern.outgoing[c].id * 32 +
                                               i + round * 7);
          auto begin = buffers.send.begin() + (c * window + i) * buffers.stride;
          std::fill(begin, begin + 17, value);
        }
      times[round] = run_iteration(17, opts, pattern, buffers, round);
      for (size_t c = 0; c < pattern.incoming.size(); ++c)
        for (int i = 0; i < window; ++i) {
          const char expected = static_cast<char>(
              1 + pattern.incoming[c].id * 32 + i + round * 7);
          auto begin =
              buffers.receive.begin() + (c * window + i) * buffers.stride;
          assert(std::all_of(begin, begin + 17,
                             [&](char b) { return b == expected; }));
        }
    }
    // Nothing has been returned to senders during payload collection.
    assert(std::all_of(buffers.outgoing_times.begin(), buffers.outgoing_times.end(),
                       [](double t) { return t == 0; }));
    exchange_timestamps(pattern, buffers);
    // Compare every raw timestamp with its receiver's retained block. This
    // detects connection, iteration, and index permutations in batched feedback.
    for (const auto &edge : pattern.connections) {
      std::vector<double> expected(2 * window);
      if (rank == edge.receiver) {
        const auto it = std::find_if(pattern.incoming.begin(), pattern.incoming.end(),
                                    [&](const Connection &c) { return c.id == edge.id; });
        std::copy_n(buffers.incoming_times.begin() +
                        (it - pattern.incoming.begin()) * 2 * window,
                    2 * window, expected.begin());
      }
      MPI_Bcast(expected.data(), 2 * window, MPI_DOUBLE, edge.receiver, pattern.comm);
      if (rank == edge.sender) {
        const auto it = std::find_if(pattern.outgoing.begin(), pattern.outgoing.end(),
                                    [&](const Connection &c) { return c.id == edge.id; });
        assert(std::equal(expected.begin(), expected.end(),
                          buffers.outgoing_times.begin() +
                              (it - pattern.outgoing.begin()) * 2 * window));
      }
    }
    std::vector<TimeLine> before(pattern.outgoing.size(), {0, -1e6, 0});
    std::vector<TimeLine> after(pattern.outgoing.size(), {0, 1e12, 0});
    record_measurements(times, buffers.outgoing_times, before, after, window, measured);
    for (const auto &m : measured.completion)
      assert(m.count == 2);
  }
  if (rank == 0)
    std::cout << "MPI cyclic graph payload tests passed\n";
  if (nranks % 2 == 0) {
    // Use real pattern construction: a hand-built hostname fixture hid the
    // empty node array that crashed disjoint-pair reports.
    {
      std::vector<std::string> args = {"chronocomm", "--mode", "one-to-one"};
      std::vector<char *> argv;
      for (auto &arg : args)
        argv.push_back(arg.data());
      Options opts =
          parse_options(static_cast<int>(argv.size()), argv.data(), rank);
      opts.window = 2;
      auto pattern = make_pattern(opts, rank, nranks, MPI_COMM_WORLD);
      assert(pattern.connections.size() == static_cast<size_t>(nranks / 2));
      assert(pattern.nodes.size() ==
             static_cast<size_t>(nranks) * MPI_MAX_PROCESSOR_NAME);
      assert(pattern.outgoing.size() == (rank < nranks / 2 ? 1u : 0u));
      assert(pattern.incoming.size() == (rank < nranks / 2 ? 0u : 1u));
      char hostname[MPI_MAX_PROCESSOR_NAME] = {};
      int length = 0;
      MPI_Get_processor_name(hostname, &length);
      assert(std::string(pattern.nodes.data() +
                         rank * MPI_MAX_PROCESSOR_NAME) == hostname);
      auto offsets = moments(pattern.outgoing.size(), 1);
      Measurements measured(pattern.outgoing.size(), opts.window, 1);
      Buffers buffers(pattern, opts.window, 1);
      buffers.prepare_timestamps(pattern, opts.window, 1);
      ClockCalibrationPlan clock_plan(pattern.comm,clock_edges(pattern),per_connection_clock);
      const auto before = calibrate(pattern, clock_plan);
      const auto times = run_iteration(1, opts, pattern, buffers, 0);
      const auto after = calibrate(pattern, clock_plan);
      exchange_timestamps(pattern, buffers);
      record_measurements({times}, buffers.outgoing_times, before, after,
                          opts.window, measured);
      for (size_t c = 0; c < before.size(); ++c) {
        assert(std::isfinite(before[c].rtt_s) && before[c].rtt_s >= 0);
        assert(after[c].timestamp_s > before[c].timestamp_s);
        assert(measured.completion[c * opts.window].count == 1);
      }
      for (bool full : {false, true}) {
        opts.full = full;
        std::ostringstream output;
        report_measurements(1, opts, pattern, offsets, measured, output, rank,
                            nranks);
        if (rank == 0) {
          for (const auto &c : pattern.connections) {
            assert(c.sender == c.id && c.receiver == c.id + nranks / 2);
            const std::string sender =
                pattern.nodes.data() + c.sender * MPI_MAX_PROCESSOR_NAME;
            const std::string receiver =
                pattern.nodes.data() + c.receiver * MPI_MAX_PROCESSOR_NAME;
            assert(!sender.empty() && !receiver.empty());
            const auto line = "# Conn " + std::to_string(c.id) + ": [" +
                              sender + ", " + receiver + "]\n";
            assert(output.str().find(line) != std::string::npos);
          }
          assert(output.str().find("# [ One-to-One ]") != std::string::npos);
          assert(output.str().find("idx 1") != std::string::npos);
        }
      }
    }
    if (rank == 0)
      std::cout << "MPI pair construction and reporting tests passed\n";
    if (nranks != 4) {
      MPI_Finalize();
      return 0;
    }
  }
  const int world_rank = rank, world_size = nranks;
  // All ranks on one logical node must be rejected, regardless of host
  // placement.
  Options invalid;
  invalid.mode = TrafficMode::one_to_many;
  bool rejected = false;
  try {
    make_active_comm(invalid, MPI_COMM_WORLD);
  } catch (const std::runtime_error &error) {
    rejected = std::string(error.what()).find("at least two nodes") !=
               std::string::npos;
  }
  assert(rejected);
  invalid.root = world_size;
  rejected = false;
  try {
    make_active_comm(invalid, MPI_COMM_WORLD);
  } catch (const std::runtime_error &error) {
    rejected = std::string(error.what()).find("outside the node range") !=
               std::string::npos;
  }
  assert(rejected);
  // Four ranks simulate two nodes with two ranks each; three ranks simulate
  // three nodes with one rank each. Exercise the production communicator split.
  MPI_Comm local;
  MPI_Comm_split(MPI_COMM_WORLD, world_size == 4 ? world_rank / 2 : world_rank,
                 world_rank, &local);
  for (auto mode : {TrafficMode::one_to_many, TrafficMode::many_to_one}) {
    for (int root = 0; root < (world_size == 4 ? 2 : world_size); ++root) {
      for (int window : {1, 3, 32}) {
        Options opts;
        opts.mode = mode;
        opts.root = root;
        opts.window = window;
        MPI_Comm active = make_active_comm(opts, local);
        const bool expected_active =
            world_size != 4 || world_rank / 2 != root || world_rank == root * 2;
        assert((active != MPI_COMM_NULL) == expected_active);
        assert(world_rank != 0 || expected_active);
        if (!expected_active)
          continue;
        MPI_Comm_rank(active, &rank);
        MPI_Comm_size(active, &nranks);
        assert(nranks == 3);
        assert(opts.root == (world_size == 4 ? root * 2 : root));
        auto pattern = make_pattern(opts, rank, nranks, active);
        assert(pattern.connections.size() == 2);
        for (const auto &c : pattern.connections) {
          assert(c.sender != c.receiver);
          assert((mode == TrafficMode::one_to_many ? c.sender : c.receiver) ==
                 opts.root);
        }
        constexpr int bytes = 17;
        Buffers buffers(pattern, window, bytes);
        Measurements measured(pattern.outgoing.size(), window, 2);
        buffers.prepare_timestamps(pattern, window, 2);
        std::vector<IterationTimes> times(2);
        ClockCalibrationPlan clock_plan(pattern.comm,clock_edges(pattern),per_connection_clock);
        const auto calibrated = calibrate(pattern, clock_plan);
        for (const auto &m : calibrated)
          assert(std::isfinite(m.rtt_s) && m.rtt_s >= 0);
        // Different payloads distinguish connections, message indices, and
        // rounds.
        for (int round = 0; round < 2; ++round) {
          for (size_t c = 0; c < pattern.outgoing.size(); ++c) {
            for (int i = 0; i < window; ++i) {
              const char value = static_cast<char>(
                  1 + pattern.outgoing[c].id * 32 + i + round * 64);
              auto begin = buffers.send.begin() + (c * window + i) * bytes;
              std::fill(begin, begin + bytes, value);
            }
          }
          times[round] = run_iteration(bytes, opts, pattern, buffers, round);
          for (size_t c = 0; c < pattern.incoming.size(); ++c) {
            for (int i = 0; i < window; ++i) {
              const char expected = static_cast<char>(
                  1 + pattern.incoming[c].id * 32 + i + round * 64);
              auto begin = buffers.receive.begin() + (c * window + i) * bytes;
              assert(std::all_of(begin, begin + bytes,
                                 [&](char b) { return b == expected; }));
            }
          }
        }
        const auto after = calibrate(pattern, clock_plan);
        exchange_timestamps(pattern, buffers);
        for (size_t c = 0; c < calibrated.size(); ++c) {
          assert(after[c].timestamp_s > calibrated[c].timestamp_s);
          for (int round = 0; round < 2; ++round)
            for (int i = 0; i < window; ++i) {
              const auto t = buffers.outgoing_times[(c * 2 + round) * window + i];
              assert(t >= calibrated[c].timestamp_s &&
                     t <= after[c].timestamp_s);
            }
        }
        record_measurements(times, buffers.outgoing_times, calibrated, after,
                            window, measured);
        assert(measured.posted.count == (pattern.outgoing.empty() ? 0 : 2));
        for (const auto &m : measured.completion)
          assert(m.count == 2);

        // Known samples distinguish exact pooling from averaging medians,
        // and exercise multiple connections owned by a non-reporting rank.
        Measurements fixture(pattern.outgoing.size(), window, 3);
        auto clocks = moments(pattern.outgoing.size(), 3);
        const double samples[2][3] = {{1, 2, 100}, {10, 11, 12}};
        if (!pattern.outgoing.empty()) {
          for (double value : {2., 4., 6.})
            fixture.posted.add_us(value);
        }
        for (size_t c = 0; c < pattern.outgoing.size(); ++c) {
          const int id = pattern.outgoing[c].id;
          for (double value : samples[id]) {
            clocks[c].add_us(value - 20);
            for (int i = 0; i < window; ++i)
              fixture.completion[c * window + i].add_us(value + i);
          }
        }
        std::ostringstream summary;
        report_measurements(bytes, opts, pattern, clocks, fixture, summary,
                            rank, nranks);
        if (rank == 0) {
          std::istringstream lines(summary.str());
          std::string line;
          int count = 0;
          while (std::getline(lines, line)) {
            if (line.empty() || line[0] == '#')
              continue;
            std::istringstream fields(line);
            std::string event;
            double median, sd;
            unsigned long long n;
            fields >> event;
            if (event == "idx") {
              int i;
              fields >> i >> median >> sd >> n;
              assert(median == 10.5 + i && n == 6);
              assert(std::abs(sd - 38.17678177461619) < 0.002);
              ++count;
            } else {
              fields >> median >> sd >> n;
              if (event == "clock_offset")
                assert(median == -9.5 && n == 6);
              else
                assert(median == 4 &&
                       n == (mode == TrafficMode::one_to_many ? 3 : 6));
            }
          }
          assert(count == window);
        }
        opts.full = true;
        std::ostringstream full;
        report_measurements(bytes, opts, pattern, clocks, fixture, full, rank,
                            nranks);
        if (rank == 0) {
          assert(full.str().find("# [ Connection 0 ]") != std::string::npos);
          assert(full.str().find("# [ Connection 1 ]") != std::string::npos);
          std::istringstream rows(full.str());
          std::string line;
          int connection = -1, sender_rows = 0, completions = 0;
          while (std::getline(rows, line)) {
            if (line.rfind("# [ Connection ", 0) == 0)
              connection = std::stoi(line.substr(15));
            if (line.empty() || line[0] == '#')
              continue;
            std::istringstream fields(line);
            std::string event;
            double median, sd;
            unsigned long long n;
            fields >> event;
            if (event == "idx") {
              int i;
              fields >> i >> median >> sd >> n;
              assert(median == (connection == 0 ? 2 : 11) + i && n == 3);
              ++completions;
            } else {
              fields >> median >> sd >> n;
              assert(n == 3);
              if (event == "clock_offset")
                assert(median == (connection == 0 ? -18 : -9));
              else {
                assert(median == 4);
                ++sender_rows;
              }
            }
          }
          assert(completions == 2 * window);
          assert(sender_rows == 2);
        }
        MPI_Comm_free(&active);
      }
    }
  }
  MPI_Comm_free(&local);
  if (world_rank == 0)
    std::cout << "MPI routing and pooled-statistics tests passed\n";
  MPI_Finalize();
}
