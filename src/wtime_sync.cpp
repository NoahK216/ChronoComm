#include <mpi.h>

#include <climits>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

struct Options {
  int iters = 1000;
  int warmup = 100;
  std::string output;
};

struct Moment {
  double sum = 0.0;
  double sum_sq = 0.0;
  double count = 0.0;

  void add_us(double value) {
    sum += value;
    sum_sq += value * value;
    count += 1.0;
  }
};

void usage(const char *prog) {
  if (prog == nullptr) {
    prog = "wtime_sync";
  }
  std::cerr << "Usage: " << prog
            << " [--iters N] [--warmup N] [--output FILE]\n"
            << "\n"
            << "Ranks are split into N/2 sender/receiver pairs. Each sender\n"
            << "estimates sender MPI_Wtime minus receiver MPI_Wtime using a\n"
            << "zero-byte ping and a receiver timestamp reply.\n";
}

int parse_int_arg(const char *text, const char *name, bool allow_zero) {
  char *end = nullptr;
  long value = std::strtol(text, &end, 10);
  if (end == text || *end != '\0' || value > INT_MAX ||
      (!allow_zero && value <= 0) || (allow_zero && value < 0)) {
    throw std::runtime_error(std::string("invalid value for ") + name);
  }
  return static_cast<int>(value);
}

Options parse_options(int argc, char **argv) {
  Options opts;
  for (int i = 1; i < argc; ++i) {
    std::string arg = argv[i];
    if (arg == "--iters") {
      if (++i >= argc) {
        throw std::runtime_error("--iters requires a value");
      }
      opts.iters = parse_int_arg(argv[i], "--iters", false);
    } else if (arg == "--warmup") {
      if (++i >= argc) {
        throw std::runtime_error("--warmup requires a value");
      }
      opts.warmup = parse_int_arg(argv[i], "--warmup", true);
    } else if (arg == "--output") {
      if (++i >= argc) {
        throw std::runtime_error("--output requires a value");
      }
      opts.output = argv[i];
    } else if (arg == "--help" || arg == "-h") {
      usage(argv[0]);
      MPI_Abort(MPI_COMM_WORLD, 0);
    } else {
      throw std::runtime_error("unknown argument: " + arg);
    }
  }
  return opts;
}

bool is_sender_rank(int rank, int pairs) { return rank < pairs; }

int peer_rank(int rank, int pairs) {
  return is_sender_rank(rank, pairs) ? rank + pairs : rank - pairs;
}

void exchange_timestamp(bool is_sender, int peer, int tag, Moment *clock_offset,
                        Moment *round_trip) {
  char token = 0;
  if (is_sender) {
    double receiver_time = 0.0;
    double start = MPI_Wtime();
    MPI_Send(&token, 0, MPI_BYTE, peer, tag, MPI_COMM_WORLD);
    MPI_Recv(&receiver_time, 1, MPI_DOUBLE, peer, tag, MPI_COMM_WORLD,
             MPI_STATUS_IGNORE);
    double end = MPI_Wtime();

    if (clock_offset != nullptr) {
      double sender_midpoint = 0.5 * (start + end);
      clock_offset->add_us((sender_midpoint - receiver_time) * 1e6);
    }
    if (round_trip != nullptr) {
      round_trip->add_us((end - start) * 1e6);
    }
  } else {
    MPI_Recv(&token, 0, MPI_BYTE, peer, tag, MPI_COMM_WORLD,
             MPI_STATUS_IGNORE);
    double receiver_time = MPI_Wtime();
    MPI_Send(&receiver_time, 1, MPI_DOUBLE, peer, tag, MPI_COMM_WORLD);
  }
}

double mean(const Moment &m) {
  if (m.count == 0.0) {
    return 0.0;
  }
  return m.sum / m.count;
}

double sample_stddev(const Moment &m) {
  if (m.count <= 1.0) {
    return 0.0;
  }
  double numerator = m.sum_sq - (m.sum * m.sum) / m.count;
  if (numerator < 0.0) {
    numerator = 0.0;
  }
  return std::sqrt(numerator / (m.count - 1.0));
}

void write_event(std::ostream &out, const char *name, const Moment &m) {
  char line[256];
  std::snprintf(line, sizeof(line), "%-18s %12.3f %12.3f %10.0f\n", name,
                mean(m), sample_stddev(m), m.count);
  out << line;
}

void reduce_and_print(const Options &opts, const Moment &clock_offset,
                      const Moment &round_trip, int rank, int pairs,
                      std::ostream &out) {
  double local[6] = {clock_offset.sum, clock_offset.sum_sq, clock_offset.count,
                     round_trip.sum, round_trip.sum_sq, round_trip.count};
  double global[6] = {};
  MPI_Reduce(local, global, 6, MPI_DOUBLE, MPI_SUM, 0, MPI_COMM_WORLD);

  if (rank != 0) {
    return;
  }

  Moment global_clock_offset{global[0], global[1], global[2]};
  Moment global_round_trip{global[3], global[4], global[5]};

  out << "# MPI Wtime sync\n";
  out << "# pairs " << pairs << "\n";
  out << "# iters " << opts.iters << "\n";
  out << "# warmup " << opts.warmup << "\n";
  out << "# Event               Mean (us)     STD (us)    Samples\n";
  write_event(out, "clock_offset", global_clock_offset);
  write_event(out, "round_trip", global_round_trip);
}

void run_benchmark(const Options &opts, int rank, int nranks, std::ostream &out) {
  if (nranks % 2 != 0) {
    if (rank == 0) {
      std::cerr << "wtime_sync requires an even number of ranks\n";
    }
    MPI_Abort(MPI_COMM_WORLD, 1);
  }

  int pairs = nranks / 2;
  bool is_sender = is_sender_rank(rank, pairs);
  int peer = peer_rank(rank, pairs);
  int tag = 9000;

  MPI_Barrier(MPI_COMM_WORLD);
  for (int i = 0; i < opts.warmup; ++i) {
    exchange_timestamp(is_sender, peer, tag, nullptr, nullptr);
  }

  Moment clock_offset;
  Moment round_trip;
  MPI_Barrier(MPI_COMM_WORLD);
  for (int i = 0; i < opts.iters; ++i) {
    exchange_timestamp(is_sender, peer, tag, &clock_offset, &round_trip);
  }

  reduce_and_print(opts, clock_offset, round_trip, rank, pairs, out);
}

int main(int argc, char **argv) {
  MPI_Init(&argc, &argv);

  int rank = 0;
  int nranks = 0;
  MPI_Comm_rank(MPI_COMM_WORLD, &rank);
  MPI_Comm_size(MPI_COMM_WORLD, &nranks);

  int rc = 0;
  try {
    Options opts = parse_options(argc, argv);
    std::ofstream file;
    std::ostream *out = &std::cout;
    if (rank == 0 && !opts.output.empty()) {
      file.open(opts.output);
      if (!file) {
        throw std::runtime_error("failed to open output file: " + opts.output);
      }
      out = &file;
    }
    run_benchmark(opts, rank, nranks, *out);
  } catch (const std::exception &ex) {
    if (rank == 0) {
      std::cerr << "error: " << ex.what() << "\n";
      usage(argv[0]);
    }
    rc = 1;
  }

  MPI_Finalize();
  return rc;
}
