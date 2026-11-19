// fl_bench: in-process benchmark driver (spec section 10, Evaluation section 4, ADR-18).
//
//   fl_bench --trace FILE --config A|B|C|D --out DIR [--threads N] [--tmax-s S]
//            [--deadline-s S] [--budget B] [--coalesce on|off] [--poll-ms MS]
//            [--caches-dropped] [--keep]
//
// One run: fresh db/keys/log directories under OUT/work, the load phase, flush + wait for
// compaction, warm-up and measured phases (closed loop, one worker per trace thread, at
// most --threads), then observation until every erasure request is COMPLETED or T_max
// (default 600 s) after the last request. Writes into OUT:
//   latency.csv           seq,thread,op,start_us,latency_us,status (Evaluation section 4)
//   erasure_timeline.csv  one row per request_erasure line (us since the replay origin)
//   statistics.json       Store::StatisticsJson at the end of observation
//   summary.json          status counts per op, validity, completion, durations
//   manifest.json         environment manifest (Evaluation section 4)
// Exit status: 0 valid run, 1 invalid run (an unexpected status), 2 usage or setup error.
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <rocksdb/db.h>
#include <rocksdb/options.h>
#include <rocksdb/version.h>
#include <sys/utsname.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "bench/replayer.h"
#include "engine/db.h"
#include "engine/json.h"
#include "engine/store.h"
#include "engine/version.h"

#ifndef FL_SOURCE_DIR
#define FL_SOURCE_DIR ""
#endif
#ifndef FL_BUILD_TYPE
#define FL_BUILD_TYPE ""
#endif
#ifndef FL_CXX_FLAGS
#define FL_CXX_FLAGS ""
#endif

namespace fs = std::filesystem;
using namespace forgetlsm;
using values::RequestState;

namespace {

int Usage(const std::string& why) {
  std::cerr << "fl_bench: " << why
            << "\nusage: fl_bench --trace FILE --config A|B|C|D --out DIR [--threads N] [--tmax-s S]"
               " [--deadline-s S] [--budget B] [--coalesce on|off] [--poll-ms MS] [--caches-dropped] [--keep]\n";
  return 2;
}

json::Value Str(const std::string& s) { return json::Value::String(s); }
json::Value Num(std::int64_t v) { return json::Value::Number(std::to_string(v)); }

std::string Trim(std::string s) {
  while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
  std::size_t i = 0;
  while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) ++i;
  return s.substr(i);
}

std::string Run(const std::string& cmd) {
  std::string out;
  if (FILE* p = popen(cmd.c_str(), "r")) {
    char buf[512];
    while (fgets(buf, sizeof buf, p)) out += buf;
    pclose(p);
  }
  return Trim(out);
}

// First "key : value" line of a /proc file whose key starts with `key`.
std::string ProcField(const char* path, const std::string& key) {
  std::ifstream f(path);
  for (std::string line; std::getline(f, line);) {
    if (line.rfind(key, 0) != 0) continue;
    auto c = line.find(':');
    if (c != std::string::npos) return Trim(line.substr(c + 1));
  }
  return "";
}

std::string OsName() {
  std::ifstream f("/etc/os-release");
  for (std::string line; std::getline(f, line);) {
    if (line.rfind("PRETTY_NAME=", 0) == 0) {
      std::string v = line.substr(12);
      if (v.size() >= 2 && v.front() == '"') v = v.substr(1, v.size() - 2);
      return v;
    }
  }
  return "";
}

// Model of the block device that holds `path` (via /sys, best effort).
std::string DiskModel(const std::string& path) {
  const std::string dev = Run("df --output=source '" + path + "' 2>/dev/null | tail -1");
  const std::string pk = Run("lsblk -no PKNAME '" + dev + "' 2>/dev/null | head -1");
  const std::string name = pk.empty() ? fs::path(dev).filename().string() : pk;
  std::ifstream f("/sys/block/" + name + "/device/model");
  std::string model;
  std::getline(f, model);
  return Trim(model.empty() ? name : model);
}

// cgroup v2 CPU quota of this process ("max 100000" = none), best effort.
std::string CpuQuota() {
  std::ifstream cg("/proc/self/cgroup");
  std::string line;
  std::getline(cg, line);
  const auto c = line.rfind(':');
  if (c == std::string::npos) return "";
  std::ifstream f("/sys/fs/cgroup" + line.substr(c + 1) + "/cpu.max");
  std::string q;
  std::getline(f, q);
  return Trim(q);
}

std::string Sha256File(const std::string& path) {
  std::ifstream f(path, std::ios::binary);
  EVP_MD_CTX* ctx = EVP_MD_CTX_new();
  EVP_DigestInit_ex(ctx, EVP_sha256(), nullptr);
  char buf[1 << 16];
  while (f.read(buf, sizeof buf) || f.gcount() > 0) EVP_DigestUpdate(ctx, buf, static_cast<std::size_t>(f.gcount()));
  unsigned char md[32];
  unsigned int n = 0;
  EVP_DigestFinal_ex(ctx, md, &n);
  EVP_MD_CTX_free(ctx);
  static const char kHex[] = "0123456789abcdef";
  std::string hex;
  for (unsigned i = 0; i < n; ++i) {
    hex += kHex[md[i] >> 4];
    hex += kHex[md[i] & 0xF];
  }
  return hex;
}

bool WriteFile(const std::string& path, const std::string& text) {
  std::ofstream f(path, std::ios::trunc);
  f << text << "\n";
  return static_cast<bool>(f);
}

// Statuses a valid run may return (Evaluation section 4): reads of erased subjects return
// ERASED, then NOT_FOUND after the tombstone; writes from authorization on SUBJECT_ERASING.
bool Expected(Code c) {
  return c == Code::kOk || c == Code::kErased || c == Code::kNotFound || c == Code::kSubjectErasing;
}

}  // namespace

int main(int argc, char** argv) {
  std::string trace_path, config, out;
  unsigned threads = 0;
  double tmax_s = 600, deadline_s = 5;
  int budget = 1, poll_ms = 1000;
  bool coalesce = false, keep = false, caches_dropped = false;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    auto next = [&]() -> const char* { return i + 1 < argc ? argv[++i] : nullptr; };
    const char* v = nullptr;
    if (a == "--keep") {
      keep = true;
      continue;
    }
    if (a == "--caches-dropped") {
      caches_dropped = true;
      continue;
    }
    if ((v = next()) == nullptr) return Usage("missing value for " + a);
    try {
      if (a == "--trace") trace_path = v;
      else if (a == "--config") config = v;
      else if (a == "--out") out = v;
      else if (a == "--threads") threads = static_cast<unsigned>(std::stoul(v));
      else if (a == "--tmax-s") tmax_s = std::stod(v);
      else if (a == "--deadline-s") deadline_s = std::stod(v);
      else if (a == "--budget") budget = std::stoi(v);
      else if (a == "--poll-ms") poll_ms = std::stoi(v);
      else if (a == "--coalesce") {
        if (std::string(v) != "on" && std::string(v) != "off") return Usage("--coalesce takes on or off");
        coalesce = std::string(v) == "on";
      } else return Usage("unknown option " + a);
    } catch (const std::exception&) {
      return Usage("bad value for " + a);
    }
  }
  if (trace_path.empty() || out.empty()) return Usage("--trace and --out are required");
  if (config != "A" && config != "B" && config != "C" && config != "D") return Usage("--config must be A, B, C or D");
  if (budget < 1 || poll_ms < 1 || tmax_s <= 0 || deadline_s <= 0) return Usage("values must be positive");

  auto parsed = bench::ParseTraceFile(trace_path);
  if (!parsed.ok()) {
    std::cerr << "fl_bench: " << parsed.status().ToString() << "\n";
    return 2;
  }
  const bench::Trace& trace = parsed.value();

  std::error_code ec;
  fs::create_directories(out, ec);
  const fs::path work = fs::path(out) / "work";
  fs::remove_all(work, ec);
  for (const char* d : {"db", "keys", "log"}) fs::create_directories(work / d, ec);
  if (ec) {
    std::cerr << "fl_bench: cannot create " << work << ": " << ec.message() << "\n";
    return 2;
  }

  const bool encrypt = config == "B" || config == "D";
  const bool background = config == "A" || config == "B";
  const Day start_day = trace.start_day.value_or(DayFromCivil(2027, 1, 1));
  SimClock clock(start_day);
  TxTimeSource tx(clock);
  StoreOptions o;
  o.encrypt = encrypt;
  if (encrypt) o.keys_dir = (work / "keys").string();
  o.cleanup = background ? CleanupMode::kBackground : CleanupMode::kPrioritized;
  o.log_dir = (work / "log").string();
  o.cleanup_budget = budget;
  o.coalesce = coalesce;
  o.cleanup_deadline_us = static_cast<std::int64_t>(deadline_s * 1e6);
  o.filecheck_poll_ms = poll_ms;  // the A/B poller is on in fl_bench (spec: once per second)
  auto opened = Store::Open((work / "db").string(), true, clock, tx, nullptr, o);
  if (!opened.ok()) {
    std::cerr << "fl_bench: open: " << opened.status().ToString() << "\n";
    return 2;
  }
  std::unique_ptr<Store> holder = std::move(opened).value();
  Store& store = *holder;

  bench::Replayer replayer(store, clock);
  bench::ReplayOptions ro;
  ro.max_threads = threads;
  double load_compact_s = 0;
  ro.after_phase = [&](bench::Phase p) {
    if (p != bench::Phase::kLoad) return;
    // Evaluation section 4: after load, flush and wait until compaction is idle.
    const auto c0 = std::chrono::steady_clock::now();
    rocksdb::DB* raw = store.db().raw();
    std::vector<rocksdb::ColumnFamilyHandle*> cfs = {store.db().versions(), store.db().subject_index(),
                                                     store.db().policy_state(), store.db().audit_meta()};
    (void)raw->Flush(rocksdb::FlushOptions(), cfs);
    (void)raw->WaitForCompact(rocksdb::WaitForCompactOptions());
    load_compact_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - c0).count();
  };
  const auto run0 = std::chrono::steady_clock::now();
  auto records = replayer.Run(trace, ro);
  if (!records.ok()) {
    std::cerr << "fl_bench: replay: " << records.status().ToString() << "\n";
    return 2;
  }
  const double replay_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - run0).count();
  const std::int64_t origin = replayer.origin_steady_us();
  auto now_us = [] {
    return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
  };

  // Observation: until every request is COMPLETED or T_max after the last request.
  std::int64_t last_request = 0;
  for (const auto& [seq, id] : replayer.request_ids()) {
    if (id == 0) continue;
    auto m = store.erasure_milestones(id);
    if (m.count(RequestState::kRequested)) last_request = std::max(last_request, m.at(RequestState::kRequested));
  }
  const std::int64_t tmax_us = static_cast<std::int64_t>(tmax_s * 1e6);
  const auto obs0 = std::chrono::steady_clock::now();
  for (;;) {
    bool all = true;
    for (const auto& [seq, id] : replayer.request_ids()) {
      if (id == 0) continue;
      auto st = store.erasure_status(id);
      if (!st.ok() || st.value().q.state != RequestState::kCompleted) all = false;
    }
    if (all || replayer.request_ids().empty() || now_us() - last_request >= tmax_us) break;
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
  const double observe_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - obs0).count();

  // latency.csv
  Status w = bench::WriteLatencyCsv((fs::path(out) / "latency.csv").string(), records.value());
  if (!w.ok()) {
    std::cerr << "fl_bench: " << w.ToString() << "\n";
    return 2;
  }
  // erasure_timeline.csv: us since the replay origin; empty = the milestone did not happen.
  int completed = 0, requests = 0;
  {
    std::ofstream f(fs::path(out) / "erasure_timeline.csv", std::ios::trunc);
    f << "seq,request_id,state,t_request,t_authorized,t_blocked,t_key_removed,t_tombstoned,t_clean,censored\n";
    for (const auto& [seq, id] : replayer.request_ids()) {
      ++requests;
      const auto m = id == 0 ? std::map<RequestState, std::int64_t>{} : store.erasure_milestones(id);
      auto st = id == 0 ? Result<ErasureStatus>(Status::NotFound("failed request")) : store.erasure_status(id);
      const bool done = st.ok() && st.value().q.state == RequestState::kCompleted;
      completed += done ? 1 : 0;
      auto cell = [&](RequestState s) -> std::string {
        if (s == RequestState::kKeyRemoved && !encrypt) return "";  // A, C: no key (D19)
        auto it = m.find(s);
        return it == m.end() ? "" : std::to_string(it->second - origin);
      };
      f << seq << "," << id << "," << (st.ok() ? values::RequestStateName(st.value().q.state) : "FAILED") << ","
        << cell(RequestState::kRequested) << "," << cell(RequestState::kAuthorized) << ","
        << cell(RequestState::kAccessBlocked) << "," << cell(RequestState::kKeyRemoved) << ","
        << cell(RequestState::kCleanupPending) << "," << cell(RequestState::kCompleted) << ","
        << (done ? 0 : 1) << "\n";
    }
  }
  WriteFile((fs::path(out) / "statistics.json").string(), store.StatisticsJson());

  // summary.json
  std::map<std::string, std::map<std::string, std::int64_t>> counts;
  std::int64_t unexpected = 0;
  // First start_us of each phase (analysis splits the measured phase into windows).
  std::map<std::string, std::int64_t> phase_start;
  for (const auto& r : records.value()) {
    auto it = phase_start.find(bench::PhaseName(r.phase));
    if (it == phase_start.end() || r.start_us < it->second) phase_start[bench::PhaseName(r.phase)] = r.start_us;
  }
  json::Value::Object phases;
  for (const auto& [name, us] : phase_start) phases[name] = Num(us);
  for (const auto& r : records.value()) {
    ++counts[bench::TraceOpName(r.kind)][CodeName(r.status)];
    if (!Expected(r.status)) ++unexpected;
  }
  json::Value::Object by_op;
  for (const auto& [op, m] : counts) {
    json::Value::Object o2;
    for (const auto& [code, n] : m) o2[code] = Num(n);
    by_op[op] = json::Value::MakeObject(std::move(o2));
  }
  auto verify = store.verify_log();
  json::Value::Object summary{
      {"config", Str(config)},
      {"operations", Num(static_cast<std::int64_t>(records.value().size()))},
      {"status_counts", json::Value::MakeObject(std::move(by_op))},
      {"phase_start_us", json::Value::MakeObject(std::move(phases))},
      {"unexpected_statuses", Num(unexpected)},
      {"valid", json::Value::Bool(unexpected == 0)},
      {"requests", Num(requests)},
      {"completed", Num(completed)},
      {"censored", Num(requests - completed)},
      {"tmax_s", json::Value::Number(std::to_string(tmax_s))},
      {"replay_s", json::Value::Number(std::to_string(replay_s))},
      {"load_flush_compact_s", json::Value::Number(std::to_string(load_compact_s))},
      {"observe_s", json::Value::Number(std::to_string(observe_s))},
      {"verify_log", Str(verify.ok() ? verify.value().ToString() : verify.status().ToString())}};
  WriteFile((fs::path(out) / "summary.json").string(), json::Canonical(json::Value::MakeObject(std::move(summary))));

  // manifest.json (Evaluation section 4).
  struct utsname u {};
  uname(&u);
  const std::string src = FL_SOURCE_DIR;
  const std::string commit = src.empty() ? "" : Run("git -C '" + src + "' rev-parse HEAD 2>/dev/null");
  const std::string dirty = src.empty() ? "" : Run("git -C '" + src + "' status --porcelain 2>/dev/null | head -1");
  json::Value::Object pinned;
  for (const auto& [k, v] : DescribePinnedOptions()) pinned[k] = Str(v);
  json::Value::Object manifest{
      {"cpu_model", Str(ProcField("/proc/cpuinfo", "model name"))},
      {"cpu_cores_online", Num(static_cast<std::int64_t>(std::thread::hardware_concurrency()))},
      {"cgroup_cpu_max", Str(CpuQuota())},
      {"ram", Str(ProcField("/proc/meminfo", "MemTotal"))},
      {"disk_model", Str(DiskModel(out))},
      {"os", Str(OsName())},
      {"kernel", Str(std::string(u.sysname) + " " + u.release)},
      {"compiler", Str(std::string("g++ ") + __VERSION__)},
      {"build_type", Str(FL_BUILD_TYPE)},
      {"cxx_flags", Str(FL_CXX_FLAGS)},
      {"rocksdb_version", Str(std::to_string(ROCKSDB_MAJOR) + "." + std::to_string(ROCKSDB_MINOR) + "." +
                              std::to_string(ROCKSDB_PATCH))},
      {"openssl_version", Str(OpenSSL_version(OPENSSL_VERSION))},
      {"forgetlsm_version", Str(version())},
      {"git_commit", Str(commit)},
      {"git_dirty", json::Value::Bool(!dirty.empty())},
      {"trace_file", Str(fs::absolute(trace_path).string())},
      {"trace_sha256", Str(Sha256File(trace_path))},
      {"seed", json::Value::Number(std::to_string(trace.seed))},
      {"config", Str(config)},
      {"encrypt", json::Value::Bool(encrypt)},
      {"cleanup", Str(background ? "background" : "prioritized")},
      {"cleanup_budget", Num(budget)},
      {"coalesce", json::Value::Bool(coalesce)},
      {"cleanup_deadline_s", json::Value::Number(std::to_string(deadline_s))},
      {"filecheck_poll_ms", Num(poll_ms)},
      {"tmax_s", json::Value::Number(std::to_string(tmax_s))},
      {"threads", Num(static_cast<std::int64_t>(threads == 0 ? static_cast<unsigned>(trace.threads) : threads))},
      {"clock", Str("sim")},
      {"start_day", Str(FormatDay(start_day))},
      {"page_cache_dropped", json::Value::Bool(caches_dropped)},
      {"pinned_rocksdb_options", json::Value::MakeObject(std::move(pinned))}};
  WriteFile((fs::path(out) / "manifest.json").string(), json::Canonical(json::Value::MakeObject(std::move(manifest))));

  Status closed = store.Close();
  holder.reset();
  if (!keep) fs::remove_all(work, ec);
  std::cout << "fl_bench " << config << ": " << records.value().size() << " ops in " << replay_s << " s, "
            << completed << "/" << requests << " requests COMPLETED, unexpected statuses " << unexpected
            << (closed.ok() ? "" : ", close: " + closed.ToString()) << "\n";
  return unexpected == 0 ? 0 : 1;
}
