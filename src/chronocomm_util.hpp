#pragma once

#include "moment.hpp"
#include <mpi.h>

#include <string>
#include <vector>

struct IterationRange {
  int max_size;
  int count;
};

struct IterationSchedule {
  int fallback;
  std::vector<IterationRange> ranges;

  int for_size(int size) const;
};

enum class TrafficMode { one_to_one, one_to_many, many_to_one, graph };
const char *mode_name(TrafficMode mode);

struct Options {
  TrafficMode mode = TrafficMode::one_to_one;
  std::vector<int> sizes = {1, 64, 256, 1024, 4096, 8192, 65536};
  int window = 1;
  IterationSchedule iters = {1000, {}};
  IterationSchedule warmup = {100, {}};
  bool full = false;
  int root = 0;
  std::string graph_file;
};

struct Connection {
  int id;
  int sender;
  int receiver;
};

struct Pattern {
  MPI_Comm comm = MPI_COMM_NULL; // Borrowed; all endpoint ranks belong to comm.
  std::vector<Connection> connections;
  std::vector<Connection> outgoing;
  std::vector<Connection> incoming;
  std::vector<char> nodes;
};

static inline std::vector<Moment> moments(size_t count, int samples) {
  std::vector<Moment> result;
  result.reserve(count);
  for (size_t i = 0; i < count; ++i)
    result.emplace_back(samples);
  return result;
}

struct Measurements {
  Moment posted;
  std::vector<Moment> completion;
  std::vector<double> starts_s; // One per iteration, shared by all outgoing slots.
  Measurements(size_t outgoing, int window, int samples)
      : posted(outgoing ? samples : 1),
        completion(moments(outgoing * window, samples)) {
    if (outgoing) starts_s.reserve(samples);
  }
};

[[noreturn]] void usage(const char *argv0);
Options parse_options(int argc, char **argv, int rank);

std::vector<Connection> make_connections(const Options &opts, int nranks);

// Collective on WORLD; node_comm groups ranks on the same node. Returns an
// owned communicator (NULL for inactive ranks). opts.root selects a node
// ordered by its first world rank, and is remapped to that hub rank in the
// result.
MPI_Comm make_active_comm(Options &opts, MPI_Comm node_comm);

Pattern make_pattern(const Options &opts, int rank, int nranks, MPI_Comm comm);

void report_measurements(int size, const Options &opts, const Pattern &pattern,
                         const std::vector<Moment> &offsets,
                         const Measurements &measurements, std::ostream &out,
                         int rank, int nranks);
