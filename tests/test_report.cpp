// Writers consume plain statistics and must work without MPI initialization.
#include "report.hpp"
#include <cassert>
#include <cstring>
#include <sstream>

int main() {
  Options opts;
  opts.mode = TrafficMode::many_to_one;
  opts.window = 1;
  Pattern pattern;
  pattern.connections = {{0, 1, 0}, {1, 2, 0}};
  pattern.nodes.resize(3 * MPI_MAX_PROCESSOR_NAME);
  for (int r = 0; r < 3; ++r)
    std::strcpy(pattern.nodes.data() + r * MPI_MAX_PROCESSOR_NAME, "host");
  Report report;
  report.full = true;
  report.connections = {{{-1, 0, 2}, {{10, 1, 3}}}, {{-2, 0, 2}, {{20, 2, 3}}}};
  report.senders = {{}, {3, 0.5, 3}, {7, 1.5, 3}};
  std::ostringstream text, csv;
  write_text_report(text, 64, opts, pattern, report);
  write_csv_header(csv);
  write_csv_report(csv, 64, opts, pattern, report);
  const auto rows = csv.str();
  assert(
      rows.find(
          "many-to-one,2,1,64,0,1,0,\"host\",\"host\",all_posted,,3,0.5,3\n") !=
      std::string::npos);
  assert(
      rows.find(
          "many-to-one,2,1,64,1,2,0,\"host\",\"host\",all_posted,,7,1.5,3\n") !=
      std::string::npos);
  assert(text.str().find("# [ Connection 1 ]") != std::string::npos);
  assert(text.str().find("Root: 0") != std::string::npos);

  // Both fan-out connections reference one sender's posting statistic.
  opts.mode = TrafficMode::one_to_many;
  pattern.connections = {{0, 0, 1}, {1, 0, 2}};
  report.senders = {{9, 0.25, 3}};
  csv.str("");
  write_csv_report(csv, 64, opts, pattern, report);
  assert(csv.str().find("0,0,1,\"host\",\"host\",all_posted,,9,0.25,3\n") !=
         std::string::npos);
  assert(csv.str().find("1,0,2,\"host\",\"host\",all_posted,,9,0.25,3\n") !=
         std::string::npos);
}
