#include "report.hpp"

#include <algorithm>
#include <cctype>
#include <climits>
#include <cstdio>
#include <iomanip>
#include <limits>
#include <locale>
#include <set>
#include <sstream>
#include <stdexcept>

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
    if (m->samples_us.size() >
        static_cast<size_t>(INT_MAX) - local_samples.size())
      throw std::runtime_error("too many samples for pooled median");
    local_samples.insert(local_samples.end(), m->samples_us.begin(),
                         m->samples_us.end());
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

static std::string csv_string(const char *value) {
  std::string result = "\"";
  for (; *value; ++value) {
    if (*value == '"')
      result += '"';
    result += *value;
  }
  return result + '"';
}

static std::string csv_prefix(int size, const Options &opts,
                              const Pattern &pattern) {
  std::string mode = mode_name(opts.mode);
  std::transform(mode.begin(), mode.end(), mode.begin(),
                 [](unsigned char c) { return std::tolower(c); });
  return mode + "," + std::to_string(pattern.connections.size()) + "," +
         std::to_string(opts.window) + "," + std::to_string(size) + ",";
}

static void print_csv_event(std::ostream &out, const std::string &prefix,
                            const Pattern &pattern, const Connection &c,
                            const char *event, int index, Statistics stats) {
  std::ostringstream row;
  row.imbue(std::locale::classic());
  row << std::setprecision(std::numeric_limits<double>::max_digits10) << prefix
      << c.id << ',' << c.sender << ',' << c.receiver << ','
      << csv_string(pattern.nodes.data() + c.sender * MPI_MAX_PROCESSOR_NAME)
      << ','
      << csv_string(pattern.nodes.data() + c.receiver * MPI_MAX_PROCESSOR_NAME)
      << ',' << event << ',';
  if (index >= 0)
    row << index;
  row << ',' << stats.median << ',' << stats.stddev << ','
      << static_cast<unsigned long long>(stats.count) << '\n';
  out << row.str();
}

static Report collect_summary(const Options &opts, const Pattern &pattern,
                              const std::vector<Moment> &offsets,
                              const Measurements &measurements, int rank,
                              int nranks) {
  Report report;
  std::vector<const Moment *> local;
  for (const auto &m : offsets)
    local.push_back(&m);
  report.summary.clock_offset = summarize(local, rank, nranks, pattern.comm);
  local.clear();
  if (!pattern.outgoing.empty())
    local.push_back(&measurements.posted);
  report.summary.all_posted = summarize(local, rank, nranks, pattern.comm);
  for (int i = 0; i < opts.window; ++i) {
    local.clear();
    for (size_t c = 0; c < pattern.outgoing.size(); ++c)
      local.push_back(&measurements.completion[c * opts.window + i]);
    report.summary.completion.push_back(
        summarize(local, rank, nranks, pattern.comm));
  }
  return report;
}

static Report collect_connections(const Options &opts, const Pattern &pattern,
                                  const std::vector<Moment> &offsets,
                                  const Measurements &measurements, int rank,
                                  int nranks) {
  const MPI_Comm comm = pattern.comm;
  // Every slot has exactly one owner. This is collection, not pooling
  // medians.
  const int width = opts.window;
  const size_t connection_fields = pattern.connections.size() * (width + 1) * 3;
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
  Report report;
  report.full = true;
  if (rank != 0)
    return report;
  auto get = [&](size_t slot) {
    return Statistics{gathered[slot], gathered[slot + 1], gathered[slot + 2]};
  };
  report.connections.resize(pattern.connections.size());
  for (const auto &c : pattern.connections) {
    const size_t base = static_cast<size_t>(c.id) * (width + 1) * 3;
    auto &connection = report.connections[c.id];
    connection.clock_offset = get(base);
    for (int i = 0; i < width; ++i)
      connection.completion.push_back(get(base + (i + 1) * 3));
  }
  report.senders.reserve(nranks);
  for (int r = 0; r < nranks; ++r)
    report.senders.push_back(get(connection_fields + r * 3));
  return report;
}

static Report collect_report(const Options &opts, const Pattern &pattern,
                             const std::vector<Moment> &offsets,
                             const Measurements &measurements, int rank,
                             int nranks) {
  return opts.full || opts.csv ? collect_connections(opts, pattern, offsets,
                                                     measurements, rank, nranks)
                               : collect_summary(opts, pattern, offsets,
                                                 measurements, rank, nranks);
}

void write_csv_header(std::ostream &out) {
  out << "mode,connections,window,size_bytes,connection_id,sender_rank,"
         "receiver_rank,sender_node,receiver_node,event,index,median_us,"
         "std_us,samples\n";
}

void write_text_report(std::ostream &out, int size, const Options &opts,
                       const Pattern &pattern, const Report &report) {
  const int nranks =
      static_cast<int>(pattern.nodes.size() / MPI_MAX_PROCESSOR_NAME);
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
        << " Root: 0 Order: message-major\n";
  }
  // Summary comparisons also need physical node pairs for baseline lookup.
  if (report.full || opts.mode != TrafficMode::graph) {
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
  if (!report.full) {
    print_event(out, "clock_offset", report.summary.clock_offset);
    print_event(out, "all_posted", report.summary.all_posted);
    for (int i = 0; i < opts.window; ++i)
      print_event(out, "idx " + std::to_string(i),
                  report.summary.completion[i]);
  } else {
    for (const auto &c : pattern.connections) {
      const auto &connection = report.connections[c.id];
      out << "# [ Connection " << c.id << " ]\n";
      print_event(out, "clock_offset", connection.clock_offset);
      print_event(out, "all_posted", report.senders[c.sender]);
      for (int i = 0; i < opts.window; ++i)
        print_event(out, "idx " + std::to_string(i), connection.completion[i]);
    }
  }
  out << '\n';
}

void write_csv_report(std::ostream &out, int size, const Options &opts,
                      const Pattern &pattern, const Report &report) {
  if (!report.full)
    throw std::invalid_argument("CSV requires connection statistics");
  const int nranks =
      static_cast<int>(pattern.nodes.size() / MPI_MAX_PROCESSOR_NAME);
  const auto prefix = csv_prefix(size, opts, pattern);
  for (const auto &c : pattern.connections) {
    const auto &connection = report.connections[c.id];
    print_csv_event(out, prefix, pattern, c, "clock_offset", -1,
                    connection.clock_offset);
    print_csv_event(out, prefix, pattern, c, "all_posted", -1,
                    report.senders[c.sender]);
    for (int i = 0; i < opts.window; ++i)
      print_csv_event(out, prefix, pattern, c, "idx", i,
                      connection.completion[i]);
  }
  if (opts.mode == TrafficMode::graph) {
    std::set<int> endpoints;
    for (const auto &c : pattern.connections) {
      endpoints.insert(c.sender);
      endpoints.insert(c.receiver);
    }
    for (int r = 0; r < nranks; ++r)
      if (!endpoints.count(r))
        out << prefix << ',' << std::to_string(r) << ",,"
            << csv_string(pattern.nodes.data() + r * MPI_MAX_PROCESSOR_NAME)
            << ",,node,,,,\n";
  }
}

void report_measurements(int size, const Options &opts, const Pattern &pattern,
                         const std::vector<Moment> &offsets,
                         const Measurements &measurements, std::ostream &out,
                         int rank, int nranks) {
  const auto report =
      collect_report(opts, pattern, offsets, measurements, rank, nranks);
  if (rank != 0)
    return;
  if (opts.csv)
    write_csv_report(out, size, opts, pattern, report);
  else
    write_text_report(out, size, opts, pattern, report);
}
