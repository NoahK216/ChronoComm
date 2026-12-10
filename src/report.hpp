#pragma once

#include "chronocomm_util.hpp"
#include <ostream>

struct Statistics {
  double median = 0, stddev = 0, count = 0;
};

struct SummaryStatistics {
  Statistics clock_offset;
  Statistics all_posted;
  std::vector<Statistics> completion;
};

struct ConnectionStatistics {
  Statistics clock_offset;
  std::vector<Statistics> completion;
};

// Collected values on rank 0. Connections are indexed by connection ID;
// posting statistics are stored once per sender rank. Summary medians are
// computed independently from pooled raw samples.
struct Report {
  bool full = false;
  SummaryStatistics summary;
  std::vector<ConnectionStatistics> connections;
  std::vector<Statistics> senders;
};

void write_csv_header(std::ostream &out);
void write_text_report(std::ostream &out, int size, const Options &opts,
                       const Pattern &pattern, const Report &report);
void write_csv_report(std::ostream &out, int size, const Options &opts,
                      const Pattern &pattern, const Report &report);

// Collective on pattern.comm. Only rank 0 writes to out. CSV callers write
// the header once with write_csv_header(), before the message-size loop.
void report_measurements(int size, const Options &opts, const Pattern &pattern,
                         const std::vector<Moment> &offsets,
                         const Measurements &measurements, std::ostream &out,
                         int rank, int nranks);
