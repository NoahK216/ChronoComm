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
#include <unistd.h>

size_t payload_alignment() {
  static const size_t alignment = [] {
    const long page = sysconf(_SC_PAGESIZE);
    if (page <= 0)
      throw std::runtime_error("cannot determine payload page alignment");
    return static_cast<size_t>(page);
  }();
  return alignment;
}

size_t payload_stride(size_t max_size) {
  const size_t alignment = payload_alignment();
  return (max_size + alignment - 1) / alignment * alignment;
}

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

  // Accept recursive comma separated lists
  if (value.find(',') != std::string::npos) {
    std::vector<int> sizes;
    std::stringstream parts(value);
    std::string part;
    if (value.back() == ',') {
      throw std::runtime_error("empty message size in --sizes");
    }
    while (std::getline(parts, part, ',')) {
      const auto parsed = parse_message_sizes(part);
      sizes.insert(sizes.end(), parsed.begin(), parsed.end());
    }
    std::sort(sizes.begin(), sizes.end());
    sizes.erase(std::unique(sizes.begin(), sizes.end()), sizes.end());
    return sizes;
  }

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
  std::cerr << "Usage: " << argv0 << " [options]\n"
            << "  --sizes SIZE|[MIN]:MAX[:INCR][,...]\n"
            << "          N selects only N; bounds may use BASE^EXP\n"
            << "  --window N\n"
            << "  --iters N|MAX:COUNT[,MAX:COUNT...]\n"
            << "  --warmup N|MAX:COUNT[,MAX:COUNT...]\n"
            << "  --clock-calibration node|connection (default: node)\n"
            << "  --mode one-to-one|one-to-many|many-to-one|graph (default: "
               "one-to-one)\n"
            << "  --graph FILE Directed edges (sets graph mode)\n"
            << "  --csv  CSV output (implies --full)\n"
            << "  -f, --full  Report each connection separately\n";
  std::exit(2);
}

Options parse_options(int argc, char **argv, int rank) {
  Options opts;
  bool mode_explicit = false;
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
      mode_explicit = true;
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
    } else if (arg == "--window") {
      opts.window = parse_int_arg("--window", need_value("--window"));
    } else if (arg == "--iters") {
      opts.iters = parse_iteration_arg("--iters", need_value("--iters"));
    } else if (arg == "--warmup") {
      opts.warmup = parse_iteration_arg("--warmup", need_value("--warmup"));
    } else if (arg == "--clock-calibration") {
      const std::string scope = need_value("--clock-calibration");
      if (scope == "node")
        opts.per_connection_clock = false;
      else if (scope == "connection")
        opts.per_connection_clock = true;
      else
        throw std::runtime_error("unknown clock calibration scope: " + scope);
    } else if (arg == "-f" || arg == "--full") {
      opts.full = true;
    } else if (arg == "--csv") {
      opts.csv = true;
      opts.full = true;
    } else if (arg == "--graph") {
      opts.graph_file = need_value("--graph");
      if (!mode_explicit)
        opts.mode = TrafficMode::graph;
    } else {
      throw std::runtime_error("unknown argument: " + arg);
    }
  }
  if (opts.mode == TrafficMode::graph) {
    if (opts.graph_file.empty())
      throw std::runtime_error("graph mode requires --graph");
    opts.full = true;
  }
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
    for (int peer = 1; peer < nranks; ++peer) {
      const bool fanout = opts.mode == TrafficMode::one_to_many;
      connections.push_back({static_cast<int>(connections.size()),
                             fanout ? 0 : peer, fanout ? peer : 0});
    }
  }
  return connections;
}

MPI_Comm make_active_comm(const Options &opts, MPI_Comm node_comm) {
  int rank;
  MPI_Comm_rank(MPI_COMM_WORLD, &rank);
  MPI_Comm active = MPI_COMM_NULL;
  if (opts.mode == TrafficMode::one_to_one || opts.mode == TrafficMode::graph) {
    MPI_Comm_dup(MPI_COMM_WORLD, &active);
    return active;
  }
  int leader = rank;
  MPI_Allreduce(&rank, &leader, 1, MPI_INT, MPI_MIN, node_comm);
  int remote = leader != 0;
  int peers = 0;
  MPI_Allreduce(&remote, &peers, 1, MPI_INT, MPI_SUM, MPI_COMM_WORLD);
  if (peers == 0)
    throw std::runtime_error("star modes need at least two nodes");
  const bool participating = remote || rank == 0;
  MPI_Comm_split(MPI_COMM_WORLD, participating ? 0 : MPI_UNDEFINED, rank,
                 &active);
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
