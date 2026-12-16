#pragma once

#include "moment.hpp"
#include <mpi.h>

#include <algorithm>
#include <cstdlib>
#include <limits>
#include <new>
#include <string>
#include <vector>

size_t payload_alignment();
size_t payload_stride(size_t max_size);

template <typename T> struct PayloadAllocator {
  using value_type = T;
  PayloadAllocator() = default;
  template <typename U> PayloadAllocator(const PayloadAllocator<U> &) {}
  T *allocate(size_t count) {
    if (count > std::numeric_limits<size_t>::max() / sizeof(T))
      throw std::bad_array_new_length();
    void *storage = nullptr;
    if (posix_memalign(&storage, std::max(payload_alignment(), alignof(T)),
                       count * sizeof(T)) != 0)
      throw std::bad_alloc();
    return static_cast<T *>(storage);
  }
  void deallocate(T *storage, size_t) noexcept { std::free(storage); }
  template <typename U> bool operator==(const PayloadAllocator<U> &) const {
    return true;
  }
  template <typename U> bool operator!=(const PayloadAllocator<U> &) const {
    return false;
  }
};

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
  bool csv = false;
  bool per_connection_clock = false;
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
  Measurements(size_t outgoing, int window, int samples)
      : posted(outgoing ? samples : 1),
        completion(moments(outgoing * window, samples)) {}
};

[[noreturn]] void usage(const char *argv0);
Options parse_options(int argc, char **argv, int rank);

std::vector<Connection> make_connections(const Options &opts, int nranks);

// Collective on WORLD; node_comm groups ranks on the same node. Returns an
// owned communicator (NULL for inactive ranks).
MPI_Comm make_active_comm(const Options &opts, MPI_Comm node_comm);

Pattern make_pattern(const Options &opts, int rank, int nranks, MPI_Comm comm);
