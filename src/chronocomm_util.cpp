#include "chronocomm_util.hpp"

#include <algorithm>
#include <array>
#include <climits>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <mpi.h>
#include <set>
#include <sstream>
#include <stdexcept>

static int parse_int_arg(const char *name, const char *value) {
  if (value == nullptr) {
    throw std::runtime_error(std::string("missing value for ") + name);
  }
  char *end = nullptr;
  long parsed = std::strtol(value, &end, 10);
  if (end == value || *end != '\0' || parsed <= 0 ||
      parsed > static_cast<long>(INT32_MAX)) {
    throw std::runtime_error(std::string("invalid positive integer for ") +
                             name + ": " + value);
  }
  return static_cast<int>(parsed);
}

static int parse_nonnegative_int_arg(const char *name, const char *value) {
  if (value == nullptr) {
    throw std::runtime_error(std::string("missing value for ") + name);
  }
  char *end = nullptr;
  long parsed = std::strtol(value, &end, 10);
  if (end == value || *end != '\0' || parsed < 0 ||
      parsed > static_cast<long>(INT32_MAX)) {
    throw std::runtime_error(std::string("invalid non-negative integer for ") +
                             name + ": " + value);
  }
  return static_cast<int>(parsed);
}

static std::vector<int> parse_message_sizes(const std::string &value) {
  constexpr int default_min = 1;
  constexpr int default_max = 65536;
  constexpr int default_increment = 2;

  auto parse_size = [](const std::string &text) {
    std::stringstream stream(text);
    long long base = 0;
    if (!(stream >> base) || base <= 0) {
      throw std::runtime_error("invalid message size for -m: " + text);
    }

    long long value = base;
    if (stream.peek() == '^') {
      stream.get();
      int exponent = -1;
      if (!(stream >> exponent) || exponent < 0) {
        throw std::runtime_error("invalid message size for -m: " + text);
      }
      value = 1;
      for (int i = 0; i < exponent; ++i) {
        if (value > INT32_MAX / base) {
          throw std::runtime_error("message size for -m is too large: " + text);
        }
        value *= base;
      }
    }

    stream >> std::ws;
    if (!stream.eof() || value > INT32_MAX) {
      throw std::runtime_error("invalid message size for -m: " + text);
    }
    return static_cast<int>(value);
  };

  std::vector<std::string> fields;
  std::stringstream stream(value);
  std::string field;
  while (std::getline(stream, field, ':')) {
    fields.push_back(field);
  }
  if (!value.empty() && value.back() == ':') {
    fields.emplace_back();
  }
  if (fields.empty() || fields.size() > 3) {
    throw std::runtime_error("invalid -m value: " + value);
  }

  int min_size;
  int max_size;
  int increment = default_increment;
  if (fields.size() == 1) {
    if (fields.front().empty()) {
      throw std::runtime_error("invalid -m value: " + value);
    }
    min_size = max_size = parse_size(fields.front());
  } else {
    min_size = fields[0].empty() ? default_min : parse_size(fields[0]);
    max_size = fields[1].empty() ? default_max : parse_size(fields[1]);
    if (fields.size() == 3) {
      increment = parse_int_arg("-m increment", fields[2].c_str());
      if (increment < 2) {
        throw std::runtime_error("-m increment must be at least 2");
      }
    }
  }

  if (min_size > max_size) {
    throw std::runtime_error("-m minimum exceeds maximum: " + value);
  }

  std::vector<int> sizes;
  for (int size = min_size; size <= max_size;) {
    sizes.push_back(size);
    if (size > max_size / increment) {
      break;
    }
    size *= increment;
  }
  return sizes;
}

int IterationSchedule::for_size(int size) const {
  for (const IterationRange &range : ranges) {
    if (size <= range.max_size) {
      return range.count;
    }
  }
  return fallback;
}

static IterationSchedule parse_iteration_arg(const std::string &arg,
                                             const std::string &value) {
  const bool allow_zero = arg == "--warmup";
  if (!allow_zero && arg != "--iters") {
    throw std::runtime_error("unsupported iteration option: " + arg);
  }

  auto parse_count = [&](const std::string &text) {
    return allow_zero ? parse_nonnegative_int_arg(arg.c_str(), text.c_str())
                      : parse_int_arg(arg.c_str(), text.c_str());
  };
  auto split_fields = [](const std::string &text, char delimiter) {
    std::vector<std::string> fields;
    std::stringstream stream(text);
    std::string field;
    while (std::getline(stream, field, delimiter)) {
      fields.push_back(field);
    }
    if (!text.empty() && text.back() == delimiter) {
      fields.emplace_back();
    }
    return fields;
  };

  // N applies to every size.
  if (value.find(',') == std::string::npos) {
    if (value.empty() || value.find(':') != std::string::npos) {
      throw std::runtime_error("invalid " + arg + " value: " + value);
    }
    return {parse_count(value), {}};
  }

  // In MAX:COUNT,...,MAX:COUNT form, each bound is inclusive. The last
  // pair supplies the count for every size above the preceding bounds.
  const std::vector<std::string> entries = split_fields(value, ',');
  std::vector<IterationRange> ranges;
  ranges.reserve(entries.size());
  int previous_max = 0;
  for (const std::string &entry : entries) {
    const std::vector<std::string> fields = split_fields(entry, ':');
    if (fields.size() != 2) {
      throw std::runtime_error("invalid " + arg + " range: " + entry);
    }
    const int max_size =
        parse_int_arg((arg + " size").c_str(), fields[0].c_str());
    if (max_size <= previous_max) {
      throw std::runtime_error(arg + " size bounds must increase: " + value);
    }
    ranges.push_back({max_size, parse_count(fields[1])});
    previous_max = max_size;
  }
  if (ranges.size() < 2) {
    throw std::runtime_error("invalid " + arg + " value: " + value);
  }

  const int fallback = ranges.back().count;
  ranges.pop_back();
  return {fallback, ranges};
}

/* API */

[[noreturn]] void usage(const char *argv0) {
  std::cerr
      << "Usage: " << argv0 << " [options]\n"
      << "  --sizes [MIN]:MAX[:INCR]\n"
      << "          N selects only N; bounds may use BASE^EXP\n"
      << "  --window N\n"
      << "  --iters N|MAX:COUNT[,MAX:COUNT...]\n"
      << "  --warmup N|MAX:COUNT[,MAX:COUNT...]\n"
      << "  --mode one-to-one|one-to-many|many-to-one|graph (default: "
         "one-to-one)\n"
      << "  --root R  Hub node for star modes (default: 0; first rank is hub)\n"
      << "  --graph FILE  Directed edges: sender receiver\n"
      << "  -f, --full  Report each connection separately\n";
  std::exit(2);
}

Options parse_options(int argc, char **argv, int rank) {
  Options opts;
  for (int i = 1; i < argc; ++i) {
    std::string arg = argv[i];
    auto need_value = [&](const char *name) -> const char * {
      if (i + 1 >= argc) {
        throw std::runtime_error(std::string("missing value for ") + name);
      }
      return argv[++i];
    };

    if (arg == "--help" || arg == "-h") {
      if (rank == 0) {
        usage(argv[0]);
      } else {
        std::exit(2);
      }
    } else if (arg == "--sizes") {
      opts.sizes = parse_message_sizes(need_value("--sizes"));
    } else if (arg == "--mode") {
      const std::string mode = need_value("--mode");
      if (mode == "one-to-one")
        opts.mode = TrafficMode::one_to_one;
      else if (mode == "one-to-many")
        opts.mode = TrafficMode::one_to_many;
      else if (mode == "many-to-one")
        opts.mode = TrafficMode::many_to_one;
      else if (mode == "graph")
        opts.mode = TrafficMode::graph;
      else
        throw std::runtime_error("unknown traffic mode: " + mode);
    } else if (arg == "--root") {
      opts.root = parse_nonnegative_int_arg("--root", need_value("--root"));
    } else if (arg == "--window") {
      opts.window = parse_int_arg("--window", need_value("--window"));
    } else if (arg == "--iters") {
      opts.iters = parse_iteration_arg("--iters", need_value("--iters"));
    } else if (arg == "--warmup") {
      opts.warmup = parse_iteration_arg("--warmup", need_value("--warmup"));
    } else if (arg == "-f" || arg == "--full") {
      opts.full = true;
    } else if (arg == "--graph") {
      opts.graph_file = need_value("--graph");
      opts.mode = TrafficMode::graph;
    } else {
      throw std::runtime_error("unknown argument: " + arg);
    }
  }
  if (opts.window > 32) {
    throw std::runtime_error(
        "--window must be at most 32 messages per connection");
  }
  if (opts.mode == TrafficMode::one_to_one && opts.root != 0) {
    throw std::runtime_error("--root applies only to star modes");
  }
  if (opts.mode == TrafficMode::graph &&
      (opts.graph_file.empty() || !opts.full || opts.root))
    throw std::runtime_error("graph mode requires --graph, --full and root 0");
  if (!opts.graph_file.empty() && opts.mode != TrafficMode::graph)
    throw std::runtime_error("--graph conflicts with --mode");
  return opts;
}

const char *mode_name(TrafficMode mode) {
  switch (mode) {
  case TrafficMode::one_to_one:
    return "One-to-One";
  case TrafficMode::one_to_many:
    return "One-to-Many";
  case TrafficMode::many_to_one:
    return "Many-to-One";
  case TrafficMode::graph:
    return "Graph";
  }
  throw std::runtime_error("invalid traffic mode");
}

std::vector<Connection> make_connections(const Options &opts, int nranks) {
  if (nranks < 2)
    throw std::runtime_error("chronocomm needs at least two ranks");
  std::vector<Connection> connections;
  if (opts.mode == TrafficMode::graph) {
    std::ifstream input(opts.graph_file);
    if (!input)
      throw std::runtime_error("cannot open graph file");
    std::string line;
    std::set<std::pair<int, int>> seen;
    while (std::getline(input, line)) {
      line = line.substr(0, line.find('#'));
      std::istringstream fields(line);
      fields >> std::ws;
      if (fields.eof())
        continue;
      Connection c{static_cast<int>(connections.size()), -1, -1};
      if (!(fields >> c.sender >> c.receiver))
        throw std::runtime_error("invalid graph edge");
      if (!(fields >> std::ws).eof() || c.sender < 0 || c.receiver < 0 ||
          c.sender >= nranks || c.receiver >= nranks ||
          c.sender == c.receiver || !seen.emplace(c.sender, c.receiver).second)
        throw std::runtime_error("invalid, duplicate or self graph edge");
      connections.push_back(c);
    }
    if (connections.empty())
      throw std::runtime_error("empty graph");
  } else if (opts.mode == TrafficMode::one_to_one) {
    if (nranks % 2)
      throw std::runtime_error("one-to-one mode needs an even rank count");
    for (int i = 0; i < nranks / 2; ++i)
      connections.push_back({i, i, i + nranks / 2});
  } else {
    if (opts.root >= nranks)
      throw std::runtime_error("--root is outside the rank range");
    for (int peer = 0; peer < nranks; ++peer) {
      if (peer == opts.root)
        continue;
      const bool fanout = opts.mode == TrafficMode::one_to_many;
      connections.push_back({static_cast<int>(connections.size()),
                             fanout ? opts.root : peer,
                             fanout ? peer : opts.root});
    }
  }
  return connections;
}

MPI_Comm make_active_comm(Options &opts, MPI_Comm node_comm) {
  int rank, nranks;
  MPI_Comm_rank(MPI_COMM_WORLD, &rank);
  MPI_Comm_size(MPI_COMM_WORLD, &nranks);
  MPI_Comm active = MPI_COMM_NULL;
  if (opts.mode == TrafficMode::one_to_one || opts.mode == TrafficMode::graph) {
    MPI_Comm_dup(MPI_COMM_WORLD, &active);
    return active;
  }
  int leader = rank;
  MPI_Allreduce(&rank, &leader, 1, MPI_INT, MPI_MIN, node_comm);
  std::vector<int> leaders(nranks);
  MPI_Allgather(&leader, 1, MPI_INT, leaders.data(), 1, MPI_INT,
                MPI_COMM_WORLD);
  std::sort(leaders.begin(), leaders.end());
  leaders.erase(std::unique(leaders.begin(), leaders.end()), leaders.end());
  if (opts.root >= static_cast<int>(leaders.size()))
    throw std::runtime_error("--root is outside the node range");
  const int hub_node = leaders[opts.root];
  int remote = leader != hub_node;
  int peers = 0;
  MPI_Allreduce(&remote, &peers, 1, MPI_INT, MPI_SUM, MPI_COMM_WORLD);
  if (peers == 0)
    throw std::runtime_error("star modes need at least two nodes");
  const bool participating = remote || rank == hub_node;
  MPI_Comm_split(MPI_COMM_WORLD, participating ? 0 : MPI_UNDEFINED, rank,
                 &active);
  if (participating) {
    int active_rank;
    MPI_Comm_rank(active, &active_rank);
    int hub = rank == hub_node ? active_rank : -1;
    MPI_Allreduce(&hub, &opts.root, 1, MPI_INT, MPI_MAX, active);
  }
  return active;
}

Pattern make_pattern(const Options &opts, int rank, int nranks, MPI_Comm comm) {
  Pattern pattern;
  pattern.comm = comm;
  pattern.connections = make_connections(opts, nranks);
  int *tag_limit = nullptr, present = 0;
  MPI_Comm_get_attr(comm, MPI_TAG_UB, &tag_limit, &present);
  if (present &&
      pattern.connections.size() > static_cast<size_t>(*tag_limit / 2))
    throw std::runtime_error("too many edges for MPI tags");
  for (const auto &c : pattern.connections) {
    if (c.sender == rank)
      pattern.outgoing.push_back(c);
    if (c.receiver == rank)
      pattern.incoming.push_back(c);
  }
  std::array<char, MPI_MAX_PROCESSOR_NAME> node{};
  int length = 0;
  MPI_Get_processor_name(node.data(), &length);
  pattern.nodes.resize(static_cast<size_t>(nranks) * MPI_MAX_PROCESSOR_NAME);
  MPI_Allgather(node.data(), MPI_MAX_PROCESSOR_NAME, MPI_CHAR,
                pattern.nodes.data(), MPI_MAX_PROCESSOR_NAME, MPI_CHAR, comm);
  return pattern;
}

struct Statistics {
  double median = 0, stddev = 0, count = 0;
};

// Pool raw samples, never per-connection medians. Called only after
// measurement.
static Statistics summarize(const std::vector<const Moment *> &moments,
                            int rank, int nranks, MPI_Comm comm) {
  std::vector<double> local_samples;
  double local[3] = {}, global[3] = {};
  for (const Moment *m : moments) {
    local[0] += m->sum;
    local[1] += m->sum_sq;
    local[2] += m->count;
    const int n = running_median_count(m->running_median.get());
    if (local_samples.size() > static_cast<size_t>(INT_MAX - n))
      throw std::runtime_error("too many samples for pooled median");
    const double *data = running_median_data(m->running_median.get());
    local_samples.insert(local_samples.end(), data, data + n);
  }
  MPI_Reduce(local, global, 3, MPI_DOUBLE, MPI_SUM, 0, comm);
  const int n = static_cast<int>(local_samples.size());
  std::vector<int> counts(nranks), displacements(nranks);
  MPI_Gather(&n, 1, MPI_INT, counts.data(), 1, MPI_INT, 0, comm);
  std::vector<double> samples;
  if (rank == 0) {
    int total = 0;
    for (int r = 0; r < nranks; ++r) {
      if (counts[r] > INT_MAX - total)
        throw std::runtime_error("pooled median exceeds MPI count limit");
      displacements[r] = total;
      total += counts[r];
    }
    samples.resize(total);
  }
  MPI_Gatherv(local_samples.data(), n, MPI_DOUBLE, samples.data(),
              counts.data(), displacements.data(), MPI_DOUBLE, 0, comm);
  Statistics result;
  if (rank == 0 && !samples.empty()) {
    auto middle = samples.begin() + samples.size() / 2;
    std::nth_element(samples.begin(), middle, samples.end());
    result.median =
        samples.size() % 2
            ? *middle
            : 0.5 * *middle + 0.5 * *std::max_element(samples.begin(), middle);
    result.count = global[2];
    result.stddev =
        global[2] > 1
            ? std::sqrt(std::max(
                  0.0, (global[1] - global[0] * global[0] / global[2]) /
                           (global[2] - 1)))
            : 0;
  }
  return result;
}

static void print_event(std::ostream &out, const std::string &name,
                        Statistics stats) {
  char line[256];
  const int n = std::snprintf(
      line, sizeof(line), "%-12s %12.3f %12.3f %10llu\n", name.c_str(),
      stats.median, stats.stddev, static_cast<unsigned long long>(stats.count));
  if (n > 0)
    out.write(line, n);
}

void report_measurements(int size, const Options &opts, const Pattern &pattern,
                         const std::vector<Moment> &offsets,
                         const Measurements &measurements, std::ostream &out,
                         int rank, int nranks) {
  const MPI_Comm comm = pattern.comm;
  if (rank == 0) {
    out << "# [ " << mode_name(opts.mode)
        << " ] [ Connections: " << pattern.connections.size()
        << " ] [ Window: " << opts.window << " ] [ Size: " << size << " ]\n";
    if (opts.mode == TrafficMode::graph) {
      out << "# Mode: graph Order: message-major\n";
      for (int r = 0; r < nranks; ++r)
        out << "# Rank " << r
            << " Node: " << pattern.nodes.data() + r * MPI_MAX_PROCESSOR_NAME
            << '\n';
    } else if (opts.mode != TrafficMode::one_to_one) {
      out << "# Mode: "
          << (opts.mode == TrafficMode::one_to_many ? "one-to-many"
                                                    : "many-to-one")
          << " Root: " << opts.root << " Order: message-major\n";
    }
    // Summary comparisons also need physical node pairs for baseline lookup.
    if (opts.full || opts.mode != TrafficMode::graph) {
      for (size_t i = 0; i < pattern.connections.size(); i++) {
        if (opts.mode == TrafficMode::graph) {
          const auto &c = pattern.connections[i];
          out << "# Connection " << c.id << " Sender: " << c.sender
              << " Receiver: " << c.receiver << '\n';
          continue;
        }
        const char *sender =
            pattern.nodes.data() +
            (pattern.connections[i].sender * MPI_MAX_PROCESSOR_NAME);
        const char *receiver =
            pattern.nodes.data() +
            (pattern.connections[i].receiver * MPI_MAX_PROCESSOR_NAME);
        out << "# Conn " << i << ": [" << sender << ", " << receiver << "]\n";
      }
    }
    out << "# Event        Median (us)     STD (us)   Samples\n";
  }

  if (!opts.full) {
    std::vector<const Moment *> local;
    for (const auto &m : offsets)
      local.push_back(&m);
    const auto clock = summarize(local, rank, nranks, comm);
    local.clear();
    if (!pattern.outgoing.empty())
      local.push_back(&measurements.posted);
    const auto posted = summarize(local, rank, nranks, comm);
    if (rank == 0) {
      print_event(out, "clock_offset", clock);
      print_event(out, "all_posted", posted);
    }
    for (int i = 0; i < opts.window; ++i) {
      local.clear();
      for (size_t c = 0; c < pattern.outgoing.size(); ++c)
        local.push_back(&measurements.completion[c * opts.window + i]);
      const auto stats = summarize(local, rank, nranks, comm);
      if (rank == 0)
        print_event(out, "idx " + std::to_string(i), stats);
    }
  } else {
    // Every slot has exactly one owner. This is collection, not pooling
    // medians.
    const int width = opts.window;
    const size_t connection_fields =
        pattern.connections.size() * (width + 1) * 3;
    const size_t fields = connection_fields + static_cast<size_t>(nranks) * 3;
    if (fields > INT_MAX)
      throw std::runtime_error("report exceeds MPI count limit");
    std::vector<double> local(fields, 0), gathered(fields, 0);
    auto pack = [&](size_t slot, const Moment &m) {
      local[slot] = m.median();
      local[slot + 1] = m.stddev();
      local[slot + 2] = m.count;
    };
    for (size_t c = 0; c < pattern.outgoing.size(); ++c) {
      const size_t base =
          static_cast<size_t>(pattern.outgoing[c].id) * (width + 1) * 3;
      pack(base, offsets[c]);
      for (int i = 0; i < opts.window; ++i)
        pack(base + (i + 1) * 3, measurements.completion[c * width + i]);
    }
    if (!pattern.outgoing.empty())
      pack(connection_fields + rank * 3, measurements.posted);
    MPI_Reduce(local.data(), gathered.data(), static_cast<int>(fields),
               MPI_DOUBLE, MPI_SUM, 0, comm);
    if (rank == 0) {
      auto get = [&](size_t slot) {
        return Statistics{gathered[slot], gathered[slot + 1],
                          gathered[slot + 2]};
      };
      for (const auto &c : pattern.connections) {
        const size_t base = static_cast<size_t>(c.id) * (width + 1) * 3;
        out << "# [ Connection " << c.id << " ]\n";
        print_event(out, "clock_offset", get(base));
        print_event(out, "all_posted", get(connection_fields + c.sender * 3));
        for (int i = 0; i < opts.window; ++i)
          print_event(out, "idx " + std::to_string(i), get(base + (i + 1) * 3));
      }
    }
  }
  if (rank == 0)
    out << '\n';
}
