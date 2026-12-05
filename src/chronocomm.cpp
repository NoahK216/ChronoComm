/* Noah Klein */
#include "chronocomm_util.hpp"
#include "timeline.hpp"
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

// Apply the first anchor immediately. These same samples will later be
// corrected in place and used for exact median reporting; no raw copy exists.
void record_measurements(IterationTimes times,
                         const std::vector<double> &receiver_times,
                         const std::vector<TimeLine> &before, int window,
                         Measurements &measured) {
  if (before.empty())
    return;
  measured.starts_s.push_back(times.start_s);
  measured.posted.add_us((times.posted_s - times.start_s) * 1e6);
  for (size_t c = 0; c < before.size(); ++c)
    for (int i = 0; i < window; i++) {
      const size_t slot = c * window + i;
      measured.completion[slot].add_us(
          ((receiver_times[slot] - times.start_s) + before[c].offset_s) * 1e6);
    }
}

void correct_measurements(const std::vector<TimeLine> &before,
                          const std::vector<TimeLine> &after, int window,
                          Measurements &measured) {
  for (size_t c = 0; c < before.size(); ++c) {
    const double span = after[c].timestamp_s - before[c].timestamp_s;
    if (!(span > 0))
      throw std::runtime_error("clock-sync timestamps must increase");
    const double drift = (after[c].offset_s - before[c].offset_s) / span;
    for (int i = 0; i < window; i++) {
      measured.completion[c * window + i].transform_us(
          [&](double latency_us, size_t iteration) {
            // L = receiver - start + offset_before. Substituting
            // receiver = L + start - offset_before into the linear drift
            // model gives L_corrected = (1+drift)*L + drift*(start-anchor).
            const double elapsed_s =
                (measured.starts_s[iteration] - before[c].timestamp_s) -
                before[c].offset_s;
            return latency_us + drift * (latency_us + elapsed_s * 1e6);
          });
    }
  }
}

IterationTimes run_iteration(int size, const Options &opts,
                             const Pattern &pattern, Buffers &buffers) {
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
  for (size_t c = 0; c < pattern.outgoing.size(); c++) {
    const auto &edge = pattern.outgoing[c];
    MPI_Irecv(buffers.outgoing_times.data() + c * w, w, MPI_DOUBLE,
              edge.receiver, 2 * edge.id + 1, comm, &buffers.feedback[c]);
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
  // Every rank services its incoming payloads before waiting for outgoing
  // feedback. This also supports ranks that both send and receive in a graph.
  for (size_t n = 0; n < buffers.receives.size(); ++n) {
    int slot = MPI_UNDEFINED;
    MPI_Waitany(static_cast<int>(buffers.receives.size()),
                buffers.receives.data(), &slot, MPI_STATUS_IGNORE);
    if (slot == MPI_UNDEFINED)
      throw std::runtime_error("unexpected inactive receive array");
    buffers.incoming_times[slot] = MPI_Wtime();
  }
  // Send feedback after all local receive timestamps have been collected, so
  // feedback posting does not interrupt observation of the payload completions.
  for (size_t c = 0; c < pattern.incoming.size(); ++c) {
    const auto &edge = pattern.incoming[c];
    MPI_Isend(buffers.incoming_times.data() + c * w, w, MPI_DOUBLE, edge.sender,
              2 * edge.id + 1, comm,
              &buffers.feedback[pattern.outgoing.size() + c]);
  }
  MPI_Waitall(static_cast<int>(buffers.feedback.size()),
              buffers.feedback.data(), MPI_STATUSES_IGNORE);
  MPI_Waitall(static_cast<int>(buffers.sends.size()), buffers.sends.data(),
              MPI_STATUSES_IGNORE);
  return {start, posted};
}

void run_profile(const Options &opts, int rank, int nranks, MPI_Comm comm) {
  Pattern pattern = make_pattern(opts, rank, nranks, comm);
  Buffers buffers(pattern, opts.window,
                  *std::max_element(opts.sizes.begin(), opts.sizes.end()));
  for (int size : opts.sizes) {
    const int iterations = opts.iters.for_size(size);
    Measurements measured(pattern.outgoing.size(), opts.window, iterations);
    for (int i = 0; i < opts.warmup.for_size(size); i++)
      run_iteration(size, opts, pattern, buffers);
    const auto before = calibrate(pattern, opts, rank);
    for (int i = 0; i < iterations; i++) {
      const auto times = run_iteration(size, opts, pattern, buffers);
      record_measurements(times, buffers.outgoing_times, before, opts.window,
                          measured);
    }
    const auto after = calibrate(pattern, opts, rank);
    correct_measurements(before, after, opts.window, measured);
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
