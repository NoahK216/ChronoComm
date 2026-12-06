/* Noah Klein */
#include "chronocomm_util.hpp"
#include "timeline.hpp"
#include <mpi.h>

#include <algorithm>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace {
constexpr int clock_calibration_iters = 1000;

struct Buffers {
  std::vector<char> send, receive;
  std::vector<MPI_Request> sends, receives, feedback;
  std::vector<double> outgoing_times, incoming_times;
  size_t stride;
  int samples_per_connection = 0;
  Buffers(const Pattern &pattern, int window, int max_size) {
    stride = max_size;
    const size_t nsends = pattern.outgoing.size() * window;
    const size_t nrecvs = pattern.incoming.size() * window;
    send.assign(nsends * stride, 1);
    receive.resize(nrecvs * stride);
    sends.resize(nsends);
    receives.resize(nrecvs);
    feedback.resize(pattern.outgoing.size() + pattern.incoming.size());
  }

  void prepare_timestamps(const Pattern &pattern, int window, int iterations) {
    if (iterations > std::numeric_limits<int>::max() / window)
      throw std::runtime_error("timestamp block exceeds MPI count limit");
    samples_per_connection = window * iterations;
    outgoing_times.assign(pattern.outgoing.size() * samples_per_connection, 0);
    incoming_times.assign(pattern.incoming.size() * samples_per_connection, 0);
  }
};

TimeLine calibrate_clock_offset(bool is_sender, int peer, int tag,
                                MPI_Comm comm) {
  TimeLine clock;
  for (int i = 0; i < clock_calibration_iters; i++) {
    if (is_sender) {
      double receiver_time = 0;
      const double start = MPI_Wtime();
      MPI_Send(nullptr, 0, MPI_BYTE, peer, tag, comm);
      MPI_Recv(&receiver_time, 1, MPI_DOUBLE, peer, tag, comm,
               MPI_STATUS_IGNORE);
      const double end = MPI_Wtime();
      clock.observe(start, receiver_time, end);
    } else {
      MPI_Recv(nullptr, 0, MPI_BYTE, peer, tag, comm, MPI_STATUS_IGNORE);
      const double receiver_time = MPI_Wtime();
      MPI_Send(&receiver_time, 1, MPI_DOUBLE, peer, tag, comm);
    }
  }
  return clock;
}

std::vector<TimeLine> calibrate(const Pattern &pattern, const Options &opts,
                                int rank) {
  const MPI_Comm comm = pattern.comm;
  std::vector<TimeLine> offsets(pattern.outgoing.size());
  MPI_Barrier(comm);
  if (opts.mode == TrafficMode::one_to_one) {
    const bool sender = !pattern.outgoing.empty();
    const auto &c =
        sender ? pattern.outgoing.front() : pattern.incoming.front();
    const auto clock =
        calibrate_clock_offset(sender, sender ? c.receiver : c.sender, 4, comm);
    if (sender)
      offsets.front() = clock;
  } else {
    // Only the two endpoints enter the exchange. Active ranks enter each stage
    // barrier; disjoint one-to-one pairs above calibrate concurrently.
    for (const auto &c : pattern.connections) {
      if (rank == c.sender) {
        const auto it = std::find_if(
            pattern.outgoing.begin(), pattern.outgoing.end(),
            [&](const Connection &local) { return local.id == c.id; });
        offsets[it - pattern.outgoing.begin()] =
            calibrate_clock_offset(true, c.receiver, 4, comm);
      } else if (rank == c.receiver) {
        calibrate_clock_offset(false, c.sender, 4, comm);
      }
      MPI_Barrier(comm);
    }
  }
  MPI_Barrier(comm);
  return offsets;
}

struct IterationTimes {
  double start_s;
  double posted_s;
};

// Raw receiver timestamps stay in connection/iteration/index order until both
// clock anchors are available. Statistics work runs outside the timing bracket.
void record_measurements(const std::vector<IterationTimes> &times,
                         const std::vector<double> &receiver_times,
                         const std::vector<TimeLine> &before,
                         const std::vector<TimeLine> &after, int window,
                         Measurements &measured) {
  if (before.empty())
    return;
  for (const auto &t : times)
    measured.posted.add_us((t.posted_s - t.start_s) * 1e6);
  for (size_t c = 0; c < before.size(); ++c) {
    for (size_t iteration = 0; iteration < times.size(); ++iteration) {
      for (int i = 0; i < window; ++i) {
        const double receiver_s =
            receiver_times[(c * times.size() + iteration) * window + i];
        measured.completion[c * window + i].add_us(
            (receiver_s + before[c].offset_at(after[c], receiver_s) -
             times[iteration].start_s) *
            1e6);
      }
    }
  }
}

IterationTimes run_iteration(int size, const Options &opts,
                             const Pattern &pattern, Buffers &buffers,
                             int iteration) {
  const MPI_Comm comm = pattern.comm;
  const int w = opts.window;
  for (int i = 0; i < w; i++) {
    for (size_t c = 0; c < pattern.incoming.size(); c++) {
      const size_t slot = c * w + i;
      const auto &edge = pattern.incoming[c];
      MPI_Irecv(buffers.receive.data() + slot * buffers.stride, size, MPI_CHAR,
                edge.sender, 2 * edge.id, comm, &buffers.receives[slot]);
    }
  }
  MPI_Barrier(comm);
  const double start = pattern.outgoing.empty() ? 0 : MPI_Wtime();
  for (int i = 0; i < w; i++) {
    for (size_t c = 0; c < pattern.outgoing.size(); ++c) {
      const size_t slot = c * w + i;
      const auto &edge = pattern.outgoing[c];
      MPI_Isend(buffers.send.data() + slot * buffers.stride, size, MPI_CHAR,
                edge.receiver, 2 * edge.id, comm, &buffers.sends[slot]);
    }
  }
  const double posted = pattern.outgoing.empty() ? 0 : MPI_Wtime();
  // Observe every incoming completion before waiting for outgoing payloads.
  // Ranks may both send and receive in a graph.
  for (size_t n = 0; n < buffers.receives.size(); ++n) {
    int slot;
    MPI_Waitany(static_cast<int>(buffers.receives.size()),
                buffers.receives.data(), &slot, MPI_STATUS_IGNORE);
    buffers.incoming_times[static_cast<size_t>(slot / w) *
                               buffers.samples_per_connection +
                           iteration * w + slot % w] = MPI_Wtime();
  }
  MPI_Waitall(static_cast<int>(buffers.sends.size()), buffers.sends.data(),
              MPI_STATUSES_IGNORE);
  return {start, posted};
}

void exchange_timestamps(const Pattern &pattern, Buffers &buffers) {
  const MPI_Comm comm = pattern.comm;
  const int count = buffers.samples_per_connection;
  // One timestamp block per connection, after the second clock sync.
  for (size_t c = 0; c < pattern.incoming.size(); ++c) {
    const auto &edge = pattern.incoming[c];
    MPI_Isend(buffers.incoming_times.data() + c * count, count, MPI_DOUBLE,
              edge.sender, 2 * edge.id + 1, comm,
              &buffers.feedback[pattern.outgoing.size() + c]);
  }
  for (size_t c = 0; c < pattern.outgoing.size(); c++) {
    const auto &edge = pattern.outgoing[c];
    MPI_Irecv(buffers.outgoing_times.data() + c * count, count, MPI_DOUBLE,
              edge.receiver, 2 * edge.id + 1, comm, &buffers.feedback[c]);
  }
  MPI_Waitall(static_cast<int>(buffers.feedback.size()),
              buffers.feedback.data(), MPI_STATUSES_IGNORE);
}

void run_profile(const Options &opts, int rank, int nranks, MPI_Comm comm) {
  Pattern pattern = make_pattern(opts, rank, nranks, comm);
  Buffers buffers(pattern, opts.window,
                  *std::max_element(opts.sizes.begin(), opts.sizes.end()));
  for (int size : opts.sizes) {
    const int iterations = opts.iters.for_size(size);
    Measurements measured(pattern.outgoing.size(), opts.window, iterations);
    buffers.prepare_timestamps(pattern, opts.window, iterations);
    std::vector<IterationTimes> times(pattern.outgoing.empty() ? 0
                                                               : iterations);
    const auto before = calibrate(pattern, opts, rank);
    // Warmups reuse iteration zero's timestamp slots; the first measured
    // iteration overwrites them without allocation or clearing in between.
    for (int i = 0; i < opts.warmup.for_size(size); i++)
      run_iteration(size, opts, pattern, buffers, 0);
    for (int i = 0; i < iterations; i++) {
      const auto t = run_iteration(size, opts, pattern, buffers, i);
      if (!times.empty())
        times[i] = t;
    }
    const auto after = calibrate(pattern, opts, rank);
    exchange_timestamps(pattern, buffers);
    record_measurements(times, buffers.outgoing_times, before, after,
                        opts.window, measured);
    // These two retained offsets are report diagnostics, not calibration
    // samples used to select an offset. Payload statistics still use medians.
    auto offsets = moments(pattern.outgoing.size(), 2);
    for (size_t c = 0; c < before.size(); ++c) {
      offsets[c].add_us(before[c].offset_s * 1e6);
      offsets[c].add_us(after[c].offset_s * 1e6);
    }
    report_measurements(size, opts, pattern, offsets, measured, std::cout, rank,
                        nranks);
  }
}
} // namespace

int main(int argc, char **argv) {
  MPI_Init(&argc, &argv);

  try {
    int rank, nranks;
    MPI_Comm_rank(MPI_COMM_WORLD, &rank);
    MPI_Comm_size(MPI_COMM_WORLD, &nranks);

    Options opts = parse_options(argc, argv, rank);
    MPI_Comm node_comm;
    MPI_Comm_split_type(MPI_COMM_WORLD, MPI_COMM_TYPE_SHARED, rank,
                        MPI_INFO_NULL, &node_comm);
    MPI_Comm active = make_active_comm(opts, node_comm);
    MPI_Comm_free(&node_comm);
    if (active == MPI_COMM_NULL) {
      MPI_Finalize();
      return 0;
    }
    MPI_Comm_rank(active, &rank);
    MPI_Comm_size(active, &nranks);
    run_profile(opts, rank, nranks, active);
    MPI_Comm_free(&active);
  } catch (const std::exception &ex) {
    int rank = 0;
    MPI_Comm_rank(MPI_COMM_WORLD, &rank);
    if (rank == 0) {
      std::cerr << "error: " << ex.what() << '\n';
    }
    MPI_Abort(MPI_COMM_WORLD, 1);
  }

  MPI_Finalize();
  return 0;
}
