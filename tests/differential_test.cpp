// T1: differential test of the RocksDB store against the reference model.
//
// The same generated operations drive both. Every operation's result must match.
// After every 100 operations, every record is queried in every read mode at the
// boundary points of ADR-6 item 4 and the results are compared exactly (record_id,
// version_id, intervals, payload, status; tokens are random and never compared).
// I1-I4 are checked on both sides, and the store is sometimes closed and reopened.
//
//   Fast profile  (make test):    seeds 1-10,  2,000 ops each.
//   Full profile  (make t1-full): seeds 1-60, 10,000 ops each (built only with FL_T1_FULL).
//   (docs/evaluation.md T1 says 1-100; reduced to 1-60 by team decision, docs/decisions.md ADR-7.)
// Seeds run in parallel threads, each with its own database directory.
// Thread count = FL_JOBS (default min(6, hardware threads)); the laptop overheats at 22.
// T1_SEEDS=first-last runs only that part of the full profile (for batched runs);
// the full profile is complete when every batch of seeds 1-60 has passed.
#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <map>
#include <mutex>
#include <random>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "engine/clock.h"
#include "engine/invariants.h"
#include "engine/model.h"
#include "engine/opgen.h"
#include "engine/store.h"
#include "model_driver.h"
#include "store_driver.h"
#include "test_util.h"

namespace forgetlsm {
namespace {

const Day kStartDay = DayFromCivil(2027, 1, 1);

struct SeedResult {
  std::uint64_t seed = 0;
  std::string error;  // empty when the seed passed
  std::uint64_t checks = 0;
  std::uint64_t queries = 0;
  std::uint64_t reopens = 0;
  std::uint64_t versions = 0;
};

std::string Describe(const Result<Version>& r) {
  return r.ok() ? FormatVersion(r.value()) : r.status().ToString();
}
std::string Describe(const Result<std::vector<Version>>& r) {
  if (!r.ok()) return r.status().ToString();
  std::string out = "[";
  for (const Version& v : r.value()) out += "{" + FormatVersion(v) + "}";
  return out + "]";
}

template <typename T>
bool Same(const Result<T>& a, const Result<T>& b) {
  if (!(a.status() == b.status())) return false;
  return !a.ok() || a.value() == b.value();
}

class SeedRun {
 public:
  SeedRun(std::uint64_t seed, const std::string& dir)
      : seed_(seed),
        mclock_(kStartDay),
        mtx_(mclock_),
        model_(mclock_, mtx_),
        mdriver_(mclock_, model_),
        sclock_(kStartDay),
        stx_(sclock_),
        sdriver_(sclock_, stx_, dir + "/db"),
        reopen_rng_(seed * 0x9E3779B97F4A7C15ULL + 1) {}

  SeedResult Run(int ops) {
    result_.seed = seed_;
    Status open = sdriver_.Open(true);
    if (!open.ok()) return Fail("open: " + open.ToString());
    OpGenerator gen(seed_);
    for (int i = 1; i <= ops; ++i) {
      GenOp op = gen.next();
      OpOutcome m = mdriver_.Apply(op);
      OpOutcome s = sdriver_.Apply(op);
      if (m.ToString() != s.ToString()) {
        return Fail("op " + op.ToString() + ": model " + m.ToString() + ", store " + s.ToString());
      }
      if (m.status.code() != op.expected) {
        return Fail("op " + op.ToString() + ": unexpected result " + m.ToString());
      }
      if (i % 100 == 0) {
        if (!CompareAll(op)) return result_;
        Status mi = check_invariants(model_);
        if (!mi.ok()) return Fail("model invariants after op " + op.ToString() + ": " + mi.ToString());
        Status si = store_checker_.Check(sdriver_.store());
        if (!si.ok()) return Fail("store invariants after op " + op.ToString() + ": " + si.ToString());
        // Reopen about one check in four, and always at the third check.
        ++result_.checks;
        if (result_.checks == 3 || reopen_rng_() % 4 == 0) {
          Status r = sdriver_.Reopen();
          if (!r.ok()) return Fail("reopen: " + r.ToString());
          ++result_.reopens;
        }
      }
    }
    for (const auto& [ext, subject] : model_.state().subjects) result_.versions += subject.version_count;
    Status c = sdriver_.store().Close();
    if (!c.ok()) return Fail("close: " + c.ToString());
    return result_;
  }

 private:
  SeedResult Fail(const std::string& what) {
    result_.error = "seed " + std::to_string(seed_) + ": " + what;
    return result_;
  }

  template <typename T>
  bool Check(const std::string& query, const Result<T>& m, const Result<T>& s, const GenOp& after) {
    ++result_.queries;
    if (Same(m, s)) return true;
    Fail("after op " + after.ToString() + ", " + query + ": model " + Describe(m) + " | store " +
         Describe(s));
    return false;
  }

  bool CompareAll(const GenOp& after) {
    Store& store = sdriver_.store();
    // Unknown record and unknown subject.
    if (!Check("history(S000001, 0)", model_.history("S000001", 0), store.history("S000001", 0), after))
      return false;
    if (!Check("read_current(NOPE, 1)", model_.read_current("NOPE", 1), store.read_current("NOPE", 1), after))
      return false;

    for (const auto& [ext, subject] : model_.state().subjects) {
      for (const auto& [rid, record] : subject.records) {
        const std::string tag = ext + "/" + std::to_string(rid);
        auto mh = model_.history(ext, rid);
        if (!Check("history " + tag, mh, store.history(ext, rid), after)) return false;
        if (!Check("read_current " + tag, model_.read_current(ext, rid), store.read_current(ext, rid), after))
          return false;
        std::set<Day> vpoints;
        std::set<TxTime> kpoints;
        for (const Version& x : mh.value()) {
          for (Day d : {x.valid_start - 1, x.valid_start, x.valid_end - 1, x.valid_end}) vpoints.insert(d);
          for (TxTime t : {x.tx_start - 1, x.tx_start, x.tx_end - 1, x.tx_end}) kpoints.insert(t);
        }
        for (Day v : vpoints) {
          if (!Check("read_valid_at " + tag + " v=" + std::to_string(v), model_.read_valid_at(ext, rid, v),
                     store.read_valid_at(ext, rid, v), after))
            return false;
        }
        for (TxTime k : kpoints) {
          if (!Check("read_known_at " + tag + " k=" + std::to_string(k), model_.read_known_at(ext, rid, k),
                     store.read_known_at(ext, rid, k), after))
            return false;
        }
        for (const Version& x : mh.value()) {
          for (Day v : {x.valid_start - 1, x.valid_start, x.valid_end - 1, x.valid_end}) {
            for (TxTime k : {x.tx_start - 1, x.tx_start, x.tx_end - 1, x.tx_end}) {
              if (!Check("read_bitemporal " + tag + " v=" + std::to_string(v) + " k=" + std::to_string(k),
                         model_.read_bitemporal(ext, rid, v, k), store.read_bitemporal(ext, rid, v, k),
                         after))
                return false;
            }
          }
        }
      }
    }
    return true;
  }

  std::uint64_t seed_;
  SimClock mclock_;
  TxTimeSource mtx_;
  ReferenceModel model_;
  ModelDriver mdriver_;
  SimClock sclock_;
  TxTimeSource stx_;
  StoreDriver sdriver_;
  StoreInvariantChecker store_checker_;
  std::mt19937_64 reopen_rng_;
  SeedResult result_;
};

// Worker threads: FL_JOBS if set (>= 1), else min(6, hardware threads), never more than seeds.
unsigned ThreadCount(std::uint64_t seeds) {
  unsigned hw = std::max(1u, std::thread::hardware_concurrency());
  unsigned jobs = std::min(6u, hw);
  if (const char* env = std::getenv("FL_JOBS")) {
    long v = std::strtol(env, nullptr, 10);
    if (v >= 1) jobs = static_cast<unsigned>(v);
  }
  return std::max(1u, std::min<unsigned>(jobs, static_cast<unsigned>(seeds)));
}

// Runs seeds [first, last] in parallel; returns one result per seed, in seed order.
std::vector<SeedResult> RunSeeds(std::uint64_t first, std::uint64_t last, int ops) {
  std::vector<SeedResult> results(last - first + 1);
  std::atomic<std::uint64_t> next{first};
  std::mutex print_mu;
  auto start = std::chrono::steady_clock::now();
  unsigned threads = ThreadCount(results.size());
  std::vector<std::thread> pool;
  for (unsigned t = 0; t < threads; ++t) {
    pool.emplace_back([&] {
      for (std::uint64_t seed = next++; seed <= last; seed = next++) {
        forgetlsm::testing::TempDir dir("t1-" + std::to_string(seed));
        SeedResult r;
        if (!dir.ok()) {
          r.seed = seed;
          r.error = "seed " + std::to_string(seed) + ": cannot create temp dir";
        } else {
          SeedRun run(seed, dir.path());
          r = run.Run(ops);
        }
        {
          std::lock_guard<std::mutex> lock(print_mu);
          double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
          std::printf("T1 seed %llu %s after %.1f s\n", static_cast<unsigned long long>(seed),
                      r.error.empty() ? "passed" : "FAILED", t);
          std::fflush(stdout);
        }
        results[seed - first] = std::move(r);
      }
    });
  }
  for (auto& th : pool) th.join();
  return results;
}

void RunProfile(const char* name, std::uint64_t first, std::uint64_t last, int ops) {
  auto start = std::chrono::steady_clock::now();
  std::vector<SeedResult> results = RunSeeds(first, last, ops);
  double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
  std::uint64_t checks = 0, queries = 0, reopens = 0, versions = 0, failed = 0;
  for (const SeedResult& r : results) {
    checks += r.checks;
    queries += r.queries;
    reopens += r.reopens;
    versions += r.versions;
    if (!r.error.empty()) {
      ++failed;
      ADD_FAILURE() << r.error;
    }
  }
  std::printf(
      "T1 %s profile: seeds %llu-%llu x %d ops, %llu seeds failed; %llu checks, %llu compared "
      "queries, %llu reopens, %llu versions at the end; %.1f s on %u threads\n",
      name, static_cast<unsigned long long>(first), static_cast<unsigned long long>(last), ops,
      static_cast<unsigned long long>(failed), static_cast<unsigned long long>(checks),
      static_cast<unsigned long long>(queries), static_cast<unsigned long long>(reopens),
      static_cast<unsigned long long>(versions), secs, ThreadCount(last - first + 1));
  std::fflush(stdout);
}

TEST(Differential, FastProfile) { RunProfile("fast", 1, 10, 2000); }

#ifdef FL_T1_FULL
TEST(Differential, FullT1Profile) {
  std::uint64_t first = 1, last = 60;
  if (const char* env = std::getenv("T1_SEEDS")) {
    unsigned long long a = 0, b = 0;
    ASSERT_EQ(std::sscanf(env, "%llu-%llu", &a, &b), 2) << "T1_SEEDS must be first-last";
    ASSERT_TRUE(a >= 1 && a <= b && b <= 60) << "T1_SEEDS must lie within 1-60";
    first = a;
    last = b;
  }
  RunProfile("full", first, last, 10000);
}
#endif

}  // namespace
}  // namespace forgetlsm
