// Small test driver for the trace replayer (fl_bench comes in P6).
//
//   forgetlsm_replay_driver TRACE DB_DIR [--deterministic] [--threads N] [--csv FILE] [--outputs]
//
// Opens a fresh store at DB_DIR (must not exist yet) with the simulated clock at
// 2027-01-01, replays TRACE, prints one summary line per op and status, optionally the
// latency CSV (Evaluation section 4) and every operation's output. --threads defaults to
// FL_JOBS (default 3) as an upper bound on worker threads.
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <string>

#include "bench/replayer.h"
#include "engine/store.h"

int main(int argc, char** argv) {
  using namespace forgetlsm;
  if (argc < 3) {
    std::fprintf(stderr, "usage: %s TRACE DB_DIR [--deterministic] [--threads N] [--csv FILE] [--outputs]\n", argv[0]);
    return 2;
  }
  const std::string trace_path = argv[1], db = argv[2];
  bench::ReplayOptions opt;
  opt.max_threads = 3;
  if (const char* env = std::getenv("FL_JOBS")) opt.max_threads = static_cast<unsigned>(std::max(1, std::atoi(env)));
  std::string csv;
  bool outputs = false;
  for (int i = 3; i < argc; ++i) {
    const std::string a = argv[i];
    if (a == "--deterministic") opt.deterministic = true;
    else if (a == "--threads" && i + 1 < argc) opt.max_threads = static_cast<unsigned>(std::max(1, std::atoi(argv[++i])));
    else if (a == "--csv" && i + 1 < argc) csv = argv[++i];
    else if (a == "--outputs") outputs = true;
    else {
      std::fprintf(stderr, "unknown argument %s\n", a.c_str());
      return 2;
    }
  }
  if (std::filesystem::exists(db)) {
    std::fprintf(stderr, "%s exists; give a new directory\n", db.c_str());
    return 2;
  }
  auto trace = bench::ParseTraceFile(trace_path);
  if (!trace.ok()) {
    std::fprintf(stderr, "%s\n", trace.status().ToString().c_str());
    return 1;
  }
  SimClock clock(DayFromCivil(2027, 1, 1));
  TxTimeSource tx(clock);
  auto store = Store::Open(db, true, clock, tx);
  if (!store.ok()) {
    std::fprintf(stderr, "%s\n", store.status().ToString().c_str());
    return 1;
  }
  bench::Replayer replayer(*store.value(), clock);
  auto records = replayer.Run(trace.value(), opt);
  if (!records.ok()) {
    std::fprintf(stderr, "%s\n", records.status().ToString().c_str());
    return 1;
  }
  std::map<std::string, int> counts;
  for (const auto& r : records.value()) {
    ++counts[std::string(bench::TraceOpName(r.kind)) + " " + CodeName(r.status)];
    if (outputs) std::printf("%llu %s\n", static_cast<unsigned long long>(r.seq), r.output.c_str());
  }
  std::printf("replayed %zu lines (seed %llu, %d trace threads, %s)\n", records.value().size(),
              static_cast<unsigned long long>(trace.value().seed), trace.value().threads,
              opt.deterministic ? "deterministic" : ("up to " + std::to_string(opt.max_threads) + " workers").c_str());
  for (const auto& [k, n] : counts) std::printf("  %-28s %d\n", k.c_str(), n);
  if (!csv.empty()) {
    Status st = bench::WriteLatencyCsv(csv, records.value());
    if (!st.ok()) {
      std::fprintf(stderr, "%s\n", st.ToString().c_str());
      return 1;
    }
    std::printf("latency CSV: %s\n", csv.c_str());
  }
  return 0;
}
