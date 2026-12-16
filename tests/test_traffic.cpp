#include "chronocomm_util.hpp"
#include <cassert>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <stdexcept>

Options options(std::vector<std::string> args) {
  args.insert(args.begin(), "chronocomm");
  std::vector<char *> argv;
  for (auto &a : args)
    argv.push_back(a.data());
  return parse_options(static_cast<int>(argv.size()), argv.data(), 0);
}

void rejects(const std::function<void()> &action) {
  bool threw = false;
  try {
    action();
  } catch (const std::runtime_error &) {
    threw = true;
  }
  assert(threw);
}

int main() {
  assert(!options({}).per_connection_clock);
  assert(!options({"--clock-calibration", "node"}).per_connection_clock);
  assert(options({"--clock-calibration", "connection"}).per_connection_clock);
  rejects([] { options({"--clock-calibration"}); });
  rejects([] { options({"--clock-calibration", ""}); });
  rejects([] { options({"--clock-calibration", "rank"}); });
  assert(options({"--sizes", "1:16,7,16,2^5"}).sizes ==
         std::vector<int>({1, 2, 4, 7, 8, 16, 32}));
  for (const auto &bad : {"1,", ",1", "1,,2", "1,0", "1,4:2"})
    rejects([&] { options({"--sizes", bad}); });
  const auto csv = options({"--csv"});
  assert(csv.csv && csv.full);
  auto opts = options({});
  assert(opts.mode == TrafficMode::one_to_one && !opts.full);
  assert(std::string(mode_name(opts.mode)) == "One-to-One");
  auto pairs = make_connections(opts, 6);
  assert(pairs.size() == 3);
  for (int i = 0; i < 3; ++i)
    assert(pairs[i].id == i && pairs[i].sender == i &&
           pairs[i].receiver == i + 3);
  {
    auto pair_opts = options({"--mode", "one-to-one"});
    auto edges = make_connections(pair_opts, 6);
    assert(edges.size() == 3);
    for (int i = 0; i < 3; ++i)
      assert(edges[i].id == i && edges[i].sender == i &&
             edges[i].receiver == i + 3);
    rejects([&] { make_connections(pair_opts, 3); });
  }
  for (const auto &mode : {"one-to-many", "many-to-one"}) {
    opts = options({"--mode", mode, "--window", "32", "-f"});
    assert(opts.full && opts.window == 32);
    auto star = make_connections(opts, 4);
    assert(star.size() == 3);
    for (int i = 0; i < 3; ++i) {
      assert(star[i].id == i);
      if (opts.mode == TrafficMode::one_to_many)
        assert(star[i].sender == 0 && star[i].receiver == i + 1);
      else
        assert(star[i].sender == i + 1 && star[i].receiver == 0);
    }
    rejects([&] { options({"--mode", mode, "--root", "0"}); });
    rejects([&] { options({"--mode", mode, "--root", "1"}); });
  }
  // Two ranks give one connection; fan-in reverses its direction.
  for (const auto &mode : {"one-to-one", "one-to-many", "many-to-one"}) {
    opts = options({"--mode", mode, "--full"});
    auto edges = make_connections(opts, 2);
    assert(edges.size() == 1);
    assert(edges[0].sender == (opts.mode == TrafficMode::many_to_one ? 1 : 0));
    assert(edges[0].receiver ==
           (opts.mode == TrafficMode::many_to_one ? 0 : 1));
  }
  // Directed graphs retain file order and reject extra payload columns.
  auto temp =
      std::filesystem::temp_directory_path() /
      ("chronocomm-traffic-" +
       std::to_string(
           std::chrono::steady_clock::now().time_since_epoch().count()));
  std::filesystem::create_directory(temp);
  auto graph = temp / "graph.edges";
  std::ofstream(graph) << "0 1\n0 2 # second edge\n2 0\n";
  auto g = options({"--graph", graph.string(), "--sizes", "64"});
  assert(g.mode == TrafficMode::graph && g.full);
  auto edges = make_connections(g, 3);
  assert(edges.size() == 3);
  assert(edges[0].id == 0 && edges[0].sender == 0 && edges[0].receiver == 1);
  assert(edges[1].id == 1 && edges[1].sender == 0 && edges[1].receiver == 2);
  assert(edges[2].id == 2 && edges[2].sender == 2 && edges[2].receiver == 0);
  rejects([&] { make_connections(g, 2); });
  for (const auto &args : std::vector<std::vector<std::string>>{
           {"--graph", graph.string()},
           {"--mode", "graph", "--graph", graph.string()},
           {"--graph", graph.string(), "--mode", "graph"},
           {"--graph", graph.string(), "--full"}}) {
    auto parsed = options(args);
    assert(parsed.mode == TrafficMode::graph && parsed.full);
    assert(parsed.graph_file == graph.string());
  }
  for (const auto &mode : {"one-to-one", "one-to-many", "many-to-one"}) {
    rejects([&] { options({"--mode", mode, "--graph", graph.string()}); });
    rejects([&] { options({"--graph", graph.string(), "--mode", mode}); });
    assert(!options({"--mode", mode}).full);
  }
  rejects([] { options({"--mode", "graph"}); });
  rejects([] { options({"--graph"}); });
  rejects([] { options({"--graph", ""}); });
  for (const auto &invalid : {"0 1 8\n", "0 1\n0 1\n", "0 0\n", ""}) {
    std::ofstream(graph) << invalid;
    rejects([&] { make_connections(g, 3); });
  }
  // A non-default star hub is expressed through graph edges.
  for (int hub = 1; hub < 4; ++hub) {
    for (bool fanout : {false, true}) {
      {
        std::ofstream output(graph);
        for (int peer = 0; peer < 4; ++peer)
          if (peer != hub)
            output << (fanout ? hub : peer) << " " << (fanout ? peer : hub)
                   << "\n";
      }
      auto star = make_connections(g, 4);
      assert(star.size() == 3);
      for (const auto &edge : star)
        assert((fanout ? edge.sender : edge.receiver) == hub);
    }
  }
  std::filesystem::remove_all(temp);
  rejects([] { options({"--mode", "many-to-many"}); });
  rejects([] { options({"--mode", "all-to-all"}); });
  rejects([] { options({"--mode"}); });
  rejects([] { options({"--root", "-1"}); });
  rejects([] { options({"--root", "1"}); });
  assert(options({}).warmup.for_size(64) == 100);
  assert(options({"--warmup", "0"}).warmup.for_size(64) == 0);
  assert(options({"--warmup", "25"}).warmup.for_size(64) == 25);
  const auto warmup = options({"--warmup", "64:0,1024:20"}).warmup;
  assert(warmup.for_size(64) == 0 && warmup.for_size(65) == 20);
  assert(warmup.for_size(4096) == 20);
  rejects([] { options({"--warmup", "-1"}); });
  rejects([] { options({"--warmup"}); });
  rejects([] { options({"--iters", "0"}); });
  const auto schedule = options({"--iters", "64:10,1024:20"}).iters;
  assert(schedule.for_size(64) == 10 && schedule.for_size(65) == 20);
  assert(schedule.for_size(4096) == 20);
  rejects([] { make_connections(options({}), 3); });
  rejects([] { make_connections(options({"--mode", "many-to-one"}), 1); });
}
