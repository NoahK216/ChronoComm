/* Noah Klein */
#include "moment.hpp"
#include "chronocomm_util.hpp"
#include <mpi.h>

#include <algorithm>
#include <iostream>
#include <stdexcept>

namespace {
constexpr int clock_calibration_iters = 1000;

struct Buffers {
  std::vector<char> send, receive;
  std::vector<MPI_Request> sends, receives, feedback;
  std::vector<double> outgoing_times, incoming_times;
  size_t stride;
  Buffers(const Pattern &pattern, int window, int max_size) {
    stride = max_size;
    const size_t nsends = pattern.outgoing.size() * window;
    const size_t nrecvs = pattern.incoming.size() * window;
    send.assign(nsends * stride, 1);
    receive.resize(nrecvs * stride);
    sends.resize(nsends);
    receives.resize(nrecvs);
    feedback.resize(pattern.outgoing.size() + pattern.incoming.size());
    outgoing_times.resize(nsends);
    incoming_times.resize(nrecvs);
  }
};

void calibrate_clock_offset(bool is_sender, int peer, int tag,
                            Moment &clock_offset, bool pair_barrier, MPI_Comm comm) {
  constexpr int clock_calibration_warmup = 100;
  double token = 0;

  for (int i = 0; i < clock_calibration_warmup; i++) {
    if (is_sender) {
      MPI_Send(&token, 1, MPI_DOUBLE, peer, tag, comm);
      MPI_Recv(&token, 1, MPI_DOUBLE, peer, tag, comm,
               MPI_STATUS_IGNORE);
    } else {
      MPI_Recv(&token, 1, MPI_DOUBLE, peer, tag, comm,
               MPI_STATUS_IGNORE);
      MPI_Send(&token, 1, MPI_DOUBLE, peer, tag, comm);
    }
  }

  if (pair_barrier)
    MPI_Barrier(comm);

  for (int i = 0; i < clock_calibration_iters; i++) {
    if (is_sender) {
      double receiver_time = 0.0;
      double start = MPI_Wtime();
      MPI_Send(&token, 1, MPI_DOUBLE, peer, tag, comm);
      MPI_Recv(&receiver_time, 1, MPI_DOUBLE, peer, tag, comm,
               MPI_STATUS_IGNORE);
      double end = MPI_Wtime();
      double sender_midpoint = (start + end) / 2.0;
      clock_offset.add_us((sender_midpoint - receiver_time) * 1e6);
    } else {
      MPI_Recv(&token, 1, MPI_DOUBLE, peer, tag, comm,
               MPI_STATUS_IGNORE);
      double receiver_time = MPI_Wtime();
      MPI_Send(&receiver_time, 1, MPI_DOUBLE, peer, tag, comm);
    }
  }
}

void calibrate(const Pattern &pattern, const Options &opts,
               std::vector<Moment> &offsets, int rank) {
  const MPI_Comm comm = pattern.comm;
  Moment unused(1);
  if (opts.mode == TrafficMode::one_to_one) {
    const bool sender = !pattern.outgoing.empty();
    const auto &c =
        sender ? pattern.outgoing.front() : pattern.incoming.front();
    calibrate_clock_offset(sender, sender ? c.receiver : c.sender, 4,
                           sender ? offsets.front() : unused, true, comm);
  } else {
    // Only the two endpoints enter the exchange. Active ranks enter each stage
    // barrier.
    for (const auto &c : pattern.connections) {
      if (rank == c.sender) {
        const auto it = std::find_if(
            pattern.outgoing.begin(), pattern.outgoing.end(),
            [&](const Connection &local) { return local.id == c.id; });
        calibrate_clock_offset(true, c.receiver, 4,
                               offsets[it - pattern.outgoing.begin()], false, comm);
      } else if (rank == c.receiver) {
        calibrate_clock_offset(false, c.sender, 4, unused, false, comm);
      }
      MPI_Barrier(comm);
    }
  }
  MPI_Barrier(comm);
}

void run_iteration(int size, const Options &opts, const Pattern &pattern,
                   Buffers &buffers, const std::vector<double> &offsets,
                   Measurements &measurements) {
  const MPI_Comm comm = pattern.comm;
  const int w = opts.window;
  for (int i = 0; i < w; i++) {
    for (size_t c = 0; c < pattern.incoming.size(); c++) {
      const size_t slot = c * w + i;
      const auto &edge = pattern.incoming[c];
      MPI_Irecv(buffers.receive.data() + slot * buffers.stride,
                size, MPI_CHAR, edge.sender, 2 * edge.id,
                comm, &buffers.receives[slot]);
    }
  }
  for (size_t c = 0; c < pattern.outgoing.size(); c++) {
    const auto &edge = pattern.outgoing[c];
    MPI_Irecv(buffers.outgoing_times.data() + c * w, w, MPI_DOUBLE,
              edge.receiver, 2 * edge.id + 1, comm, &buffers.feedback[c]);
  }
  MPI_Barrier(comm);
  const double start = pattern.outgoing.empty() ? 0 : MPI_Wtime();
  for (int i = 0; i < w; ++i) {
    for (size_t c = 0; c < pattern.outgoing.size(); ++c) {
      const size_t slot = c * w + i;
      const auto &edge = pattern.outgoing[c];
      MPI_Isend(buffers.send.data() + slot * buffers.stride, size, MPI_CHAR,
                edge.receiver, 2 * edge.id, comm, &buffers.sends[slot]);
    }
  }
  const double posted = pattern.outgoing.empty() ? 0 : MPI_Wtime();
  // Every rank services its incoming payloads before waiting for outgoing
  // feedback. This also supports ranks that both send and receive in a graph.
  for (size_t n = 0; n < buffers.receives.size(); ++n) {
    int slot = MPI_UNDEFINED;
    MPI_Waitany(static_cast<int>(buffers.receives.size()), buffers.receives.data(),
                &slot, MPI_STATUS_IGNORE);
    if (slot == MPI_UNDEFINED) throw std::runtime_error("unexpected inactive receive array");
    buffers.incoming_times[slot] = MPI_Wtime();
  }
  // Send feedback after all local receive timestamps have been collected, so
  // feedback posting does not interrupt observation of the payload completions.
  for (size_t c = 0; c < pattern.incoming.size(); ++c) {
    const auto &edge = pattern.incoming[c];
    MPI_Isend(buffers.incoming_times.data() + c * w, w, MPI_DOUBLE,
              edge.sender, 2 * edge.id + 1, comm,
              &buffers.feedback[pattern.outgoing.size() + c]);
  }
  MPI_Waitall(static_cast<int>(buffers.feedback.size()), buffers.feedback.data(), MPI_STATUSES_IGNORE);
  if (!pattern.outgoing.empty()) measurements.posted.add_us((posted - start) * 1e6);
  for (size_t c = 0; c < pattern.outgoing.size(); c++) {
    for (int i = 0; i < w; i++) {
      const size_t slot = c * w + i;
      measurements.completion[slot].add_us(
          (buffers.outgoing_times[slot] - start) * 1e6 + offsets[c]);
    }
  }
  MPI_Waitall(static_cast<int>(buffers.sends.size()), buffers.sends.data(), MPI_STATUSES_IGNORE);
}

void run_profile(const Options &opts, int rank, int nranks, MPI_Comm comm) {
  Pattern pattern = make_pattern(opts, rank, nranks, comm);
  Buffers buffers(pattern, opts.window,
                  *std::max_element(opts.sizes.begin(), opts.sizes.end()));
  for (int size : opts.sizes) {
    auto offsets = moments(pattern.outgoing.size(), clock_calibration_iters);
    Measurements warmup(pattern.outgoing.size(), opts.window,
                        std::max(1, opts.warmup.for_size(size)));
    Measurements measured(pattern.outgoing.size(), opts.window,
                          opts.iters.for_size(size));
    calibrate(pattern, opts, offsets, rank);
    std::vector<double> offset_us;
    for (const auto &m : offsets)
      offset_us.push_back(m.median());
    for (int i = 0; i < opts.warmup.for_size(size); i++)
      run_iteration(size, opts, pattern, buffers, offset_us, warmup);
    for (int i = 0; i < opts.iters.for_size(size); ++i)
      run_iteration(size, opts, pattern, buffers, offset_us, measured);
    report_measurements(size, opts, pattern, offsets, measured, std::cout, rank, nranks);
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
