#pragma once
#include "timeline.hpp"
#include <algorithm>
#include <array>
#include <map>
#include <mpi.h>
#include <set>
#include <stdexcept>
#include <utility>
#include <vector>

// Minimum-RTT probes have no discarded warmups. The selected tuple, including
// its receiver-clock timestamp, is copied intact to every participating rank.
inline TimeLine clock_exchange(bool sender, int peer, MPI_Comm comm,
                               int rounds) {
  TimeLine result;
  for (int i = 0; i < rounds; ++i) {
    if (sender) {
      double remote = 0;
      const double begin = MPI_Wtime();
      MPI_Send(nullptr, 0, MPI_BYTE, peer, 4, comm);
      MPI_Recv(&remote, 1, MPI_DOUBLE, peer, 4, comm, MPI_STATUS_IGNORE);
      result.observe(begin, remote, MPI_Wtime());
    } else {
      MPI_Recv(nullptr, 0, MPI_BYTE, peer, 4, comm, MPI_STATUS_IGNORE);
      const double remote = MPI_Wtime();
      MPI_Send(&remote, 1, MPI_DOUBLE, peer, 4, comm);
    }
  }
  return result;
}
using ClockEdge = std::pair<int, int>;
// Deterministic greedy edge coloring: no rank/node appears twice in a stage.
inline std::vector<std::vector<int>>
clock_stages(const std::vector<ClockEdge> &edges) {
  std::vector<std::vector<int>> stages;
  std::vector<std::set<int>> used;
  for (size_t i = 0; i < edges.size(); ++i) {
    const auto [a, b] = edges[i];
    size_t stage = 0;
    while (stage < used.size() &&
           (used[stage].count(a) || used[stage].count(b)))
      ++stage;
    if (stage == used.size()) {
      used.emplace_back();
      stages.emplace_back();
    }
    used[stage].insert(a);
    used[stage].insert(b);
    stages[stage].push_back(static_cast<int>(i));
  }
  return stages;
}
inline TimeLine reverse_clock(const TimeLine &clock) {
  // The same selected midpoint expressed on the original sender's clock.
  return {-clock.offset_s, clock.timestamp_s + clock.offset_s, clock.rtt_s};
}
class ClockCalibrationPlan {
  MPI_Comm comm_, local_ = MPI_COMM_NULL;
  int rank_ = 0, leader_ = 0, rounds_;
  bool per_connection_;
  std::vector<ClockEdge> connections_, exchanges_;
  std::vector<int> leaders_;
  std::vector<std::vector<int>> stages_;

public:
  ClockCalibrationPlan(MPI_Comm comm, std::vector<ClockEdge> connections,
                       bool per_connection = false, int rounds = 128)
      : comm_(comm), rounds_(rounds), per_connection_(per_connection),
        connections_(std::move(connections)) {
    if (rounds < 1)
      throw std::runtime_error("clock calibration rounds must be positive");
    int size = 0;
    MPI_Comm_rank(comm_, &rank_);
    MPI_Comm_size(comm_, &size);
    for (const auto &[a, b] : connections_)
      if (a < 0 || b < 0 || a >= size || b >= size || a == b)
        throw std::runtime_error("invalid calibration connection");
    if (per_connection_) {
      exchanges_ = connections_;
    } else {
      MPI_Comm_split_type(comm_, MPI_COMM_TYPE_SHARED, rank_, MPI_INFO_NULL,
                          &local_);
      MPI_Allreduce(&rank_, &leader_, 1, MPI_INT, MPI_MIN, local_);
      leaders_.resize(size);
      MPI_Allgather(&leader_, 1, MPI_INT, leaders_.data(), 1, MPI_INT, comm_);
      std::set<ClockEdge> pairs;
      for (const auto &[a, b] : connections_) {
        const int x = leaders_[a], y = leaders_[b];
        if (x != y)
          pairs.emplace(std::min(x, y), std::max(x, y));
      }
      exchanges_.assign(pairs.begin(), pairs.end());
    }
    stages_ = clock_stages(exchanges_);
  }
  ClockCalibrationPlan(const ClockCalibrationPlan &) = delete;
  ClockCalibrationPlan &operator=(const ClockCalibrationPlan &) = delete;
  ~ClockCalibrationPlan() {
    if (local_ != MPI_COMM_NULL)
      MPI_Comm_free(&local_);
  }
  size_t exchange_count() const { return exchanges_.size(); }
  size_t stage_count() const { return stages_.size(); }
  bool per_connection() const { return per_connection_; }
  const std::vector<ClockEdge> &exchange_edges() const { return exchanges_; }
  const std::vector<std::vector<int>> &schedule() const { return stages_; }
  std::vector<TimeLine> calibrate() const {
    std::vector<TimeLine> selected(exchanges_.size());
    MPI_Barrier(comm_);
    for (const auto &stage : stages_) {
      for (int i : stage) {
        const auto [a, b] = exchanges_[i];
        if (rank_ == a)
          selected[i] = clock_exchange(true, b, comm_, rounds_);
        else if (rank_ == b)
          clock_exchange(false, a, comm_, rounds_);
        if (!per_connection_) {
          std::array<double, 3> packet{};
          if (rank_ == a) {
            const auto &c = selected[i];
            packet = {c.offset_s, c.timestamp_s, c.rtt_s};
            MPI_Send(packet.data(), 3, MPI_DOUBLE, b, 5, comm_);
          } else if (rank_ == b)
            MPI_Recv(packet.data(), 3, MPI_DOUBLE, a, 5, comm_,
                     MPI_STATUS_IGNORE);
          if (leader_ == a || leader_ == b) {
            // local rank zero is the lowest active rank on this shared node.
            MPI_Bcast(packet.data(), 3, MPI_DOUBLE, 0, local_);
            selected[i] = {packet[0], packet[1], packet[2]};
          }
        }
      }
      MPI_Barrier(comm_);
    }
    std::vector<TimeLine> result(connections_.size());
    if (per_connection_) {
      for (size_t i = 0; i < connections_.size(); ++i)
        if (connections_[i].first == rank_)
          result[i] = selected[i];
    } else {
      double local_time = rank_ == leader_ ? MPI_Wtime() : 0;
      MPI_Bcast(&local_time, 1, MPI_DOUBLE, 0, local_);
      for (size_t i = 0; i < connections_.size(); ++i) {
        const auto [a, b] = connections_[i];
        if (a != rank_)
          continue;
        const int x = leaders_[a], y = leaders_[b];
        if (x == y) {
          result[i] = {0, local_time, 0};
          continue;
        }
        const ClockEdge pair{std::min(x, y), std::max(x, y)};
        const auto at =
            std::lower_bound(exchanges_.begin(), exchanges_.end(), pair) -
            exchanges_.begin();
        result[i] = x < y ? selected[at] : reverse_clock(selected[at]);
      }
    }
    MPI_Barrier(comm_);
    return result;
  }
};
