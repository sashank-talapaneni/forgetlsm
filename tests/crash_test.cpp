// T4 atomic commit (docs/evaluation.md): SIGKILL the process at random points during
// corrections, reopen, check I1-I4; each correction is entirely present or entirely absent.
//
// Each run r (seed = r) starts tests/crash_child.cpp, which applies generated operations
// (mostly corrections) and appends the index of every completed operation to an ack file.
// The run's PRNG picks how the child dies:
//   - timer: the parent sends SIGKILL a random 0-45 ms (drawn in microseconds) after the
//     child is ready; the child needs about 55 ms for its 2,000 operations, so the kill
//     lands at an arbitrary instruction, including inside DB::Write;
//   - failpoint: the child kills itself at the N-th hit of one of the six commit
//     failpoints (failpoint.h): before the batch is built, between building and writing,
//     or right after the write.
// The parent then reopens the database (a real restart: fresh TxTimeSource), checks
// I1-I4 (StoreInvariantChecker), and replays the same operations on the reference model:
// the store must equal the model after exactly the acknowledged operations (the in-flight
// operation is absent) or after one more (it is entirely present). Anything else, a
// partial commit or a lost acknowledged commit, fails. Finally one more commit checks
// that its T is above everything stored (ADR-9 item 1).
//
// Profiles: `make test` runs runs 1-20; `make t4-full` runs 1-200 (T4_RUNS=a-b runs a part).
// One child at a time; children inherit the parent's nice level.
#include <signal.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <gtest/gtest.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "crash_ops.h"
#include "engine/clock.h"
#include "engine/invariants.h"
#include "engine/model.h"
#include "engine/opgen.h"
#include "engine/store.h"
#include "model_driver.h"
#include "state_text.h"
#include "test_util.h"

#ifndef FL_CRASH_CHILD
#error "FL_CRASH_CHILD (path of forgetlsm_crash_child) must be defined by CMake"
#endif

namespace forgetlsm {
namespace {

using namespace std::chrono_literals;
using testing::StateText;
using testing::TempDir;

constexpr long kChildOps = 2000;

const char* const kFailpoints[] = {"correct.before_build", "correct.after_build",
                                   "correct.after_write",  "insert.before_build",
                                   "insert.after_build",   "insert.after_write"};

struct RunResult {
  std::string error;     // empty = passed
  std::string how;       // kill method
  long acked = 0;        // operations acknowledged before the kill
  bool killed = false;   // the child died of SIGKILL (else it finished)
  bool in_flight_present = false;
};

long LastAck(const std::string& path) {
  std::ifstream in(path);
  long last = -1, v = 0;
  while (in >> v) last = v;
  return last;
}

RunResult RunOnce(std::uint64_t run) {
  RunResult res;
  TempDir dir("t4-" + std::to_string(run));
  if (!dir.ok()) {
    res.error = "no temp dir";
    return res;
  }
  const std::string db = dir.sub("db"), acks = dir.sub("acks");
  std::mt19937_64 rng(run);
  const std::uint64_t seed = run;
  // 1 in 3 runs: timer; else one of the six failpoints (inserts are rarer, so their
  // hit numbers are drawn from a smaller range).
#ifdef FL_FAILPOINTS
  const int mode = static_cast<int>(rng() % 9);  // 0-2 timer, 3-8 failpoint
#else
  const int mode = 0;
#endif
  std::vector<std::string> args = {FL_CRASH_CHILD, db, acks, std::to_string(seed), std::to_string(kChildOps)};
  long delay_us = 0;
  if (mode < 3) {
    delay_us = static_cast<long>(rng() % 45001);
    res.how = "timer " + std::to_string(delay_us) + " us";
  } else {
    const char* fp = kFailpoints[mode - 3];
    const bool insert = std::string(fp).rfind("insert", 0) == 0;
    const long hit = 1 + static_cast<long>(rng() % (insert ? 150 : 1200));
    args.push_back(fp);
    args.push_back(std::to_string(hit));
    res.how = std::string(fp) + " hit " + std::to_string(hit);
  }
  std::vector<char*> argv;
  for (auto& a : args) argv.push_back(a.data());
  argv.push_back(nullptr);

  const pid_t pid = ::fork();
  if (pid < 0) {
    res.error = "fork failed";
    return res;
  }
  if (pid == 0) {
    ::execv(argv[0], argv.data());
    ::_exit(127);
  }
  if (mode < 3) {
    // Wait until the child has opened the store (ack 0), then kill it after the delay.
    const auto deadline = std::chrono::steady_clock::now() + 20s;
    while (LastAck(acks) < 0 && std::chrono::steady_clock::now() < deadline) {
      int st = 0;
      if (::waitpid(pid, &st, WNOHANG) == pid) {
        res.error = "child exited before opening the store";
        return res;
      }
      std::this_thread::sleep_for(1ms);
    }
    std::this_thread::sleep_for(std::chrono::microseconds(delay_us));
    ::kill(pid, SIGKILL);  // ESRCH if it already finished: fine
  }
  int status = 0;
  if (::waitpid(pid, &status, 0) != pid) {
    res.error = "waitpid failed";
    return res;
  }
  res.killed = WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL;
  if (!res.killed && !(WIFEXITED(status) && WEXITSTATUS(status) == 0)) {
    res.error = "child failed: status " + std::to_string(status);
    return res;
  }
  res.acked = LastAck(acks);
  if (res.acked < 0) {  // killed before the store was open: nothing to check but the open
    res.acked = 0;
  }

  // Real restart: fresh clock (reading the start day) and a fresh TxTimeSource.
  SimClock clock(testing::kCrashStartDay);
  TxTimeSource tx(clock);
  auto opened = Store::Open(db, true, clock, tx);
  if (!opened.ok()) {
    res.error = "reopen: " + opened.status().ToString();
    return res;
  }
  std::unique_ptr<Store> store = std::move(opened).value();
  StoreInvariantChecker checker;
  Status inv = checker.Check(*store);
  if (!inv.ok()) {
    res.error = "I1-I4 after restart: " + inv.ToString();
    return res;
  }

  // The model after exactly `acked` operations, then after one more.
  SimClock mclock(testing::kCrashStartDay);
  TxTimeSource mtx(mclock);
  ReferenceModel model(mclock, mtx);
  ModelDriver driver(mclock, model);
  OpGenerator gen(seed, testing::CrashOpOptions());
  for (long i = 1; i <= res.acked; ++i) driver.Apply(gen.next());
  const std::string store_text = StateText(*store);
  if (store_text != StateText(model)) {
    if (res.acked == kChildOps) {
      res.error = "child finished all operations but the store differs from the model";
      return res;
    }
    driver.Apply(gen.next());
    if (store_text != StateText(model)) {
      res.error = "store equals neither the model after " + std::to_string(res.acked) +
                  " operations nor after " + std::to_string(res.acked + 1) +
                  ": a partial commit or a lost acknowledged commit";
      return res;
    }
    res.in_flight_present = true;
  }
  // D3 after the restart: a new commit's T is above everything stored.
  auto max = store->ScanMaxTxTime();
  auto rid = store->insert_record("AFTER-RESTART", testing::kCrashStartDay, "x", testing::kCrashStartDay, 0);
  if (!max.ok() || !rid.ok()) {
    res.error = "post-restart insert failed";
    return res;
  }
  if (max.value() != kNoTxTime && static_cast<TxTime>(rid.value() >> 8) <= max.value()) {
    res.error = "post-restart T not above the stored maximum";
  }
  return res;
}

void RunRange(std::uint64_t first, std::uint64_t last) {
  int failures = 0, killed = 0, present = 0, by_timer = 0;
  const auto start = std::chrono::steady_clock::now();
  for (std::uint64_t run = first; run <= last; ++run) {
    RunResult r = RunOnce(run);
    std::printf("T4 run %llu (seed %llu): %s, %s, acked %ld, in-flight op %s%s%s\n",
                static_cast<unsigned long long>(run), static_cast<unsigned long long>(run), r.how.c_str(),
                r.killed ? "killed" : "finished", r.acked, r.in_flight_present ? "present" : "absent",
                r.error.empty() ? "" : "  FAILED: ", r.error.c_str());
    std::fflush(stdout);
    EXPECT_TRUE(r.error.empty()) << "T4 run " << run << " (reproduce: T4_RUNS=" << run << "-" << run
                                 << "): " << r.how << ": " << r.error;
    failures += r.error.empty() ? 0 : 1;
    killed += r.killed ? 1 : 0;
    present += r.in_flight_present ? 1 : 0;
    by_timer += r.how.rfind("timer", 0) == 0 ? 1 : 0;
  }
  const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
  std::printf("T4 runs %llu-%llu: %d failed; %d killed (%d by timer), in-flight op present in %d; %.1f s\n",
              static_cast<unsigned long long>(first), static_cast<unsigned long long>(last), failures,
              killed, by_timer, present, secs);
}

// Parses T4_RUNS=first-last within [1, max]; defaults to [1, def_last].
bool Range(std::uint64_t def_last, std::uint64_t max, std::uint64_t* first, std::uint64_t* last) {
  *first = 1;
  *last = def_last;
  if (const char* env = std::getenv("T4_RUNS")) {
    unsigned long long a = 0, b = 0;
    if (std::sscanf(env, "%llu-%llu", &a, &b) != 2 || a < 1 || a > b || b > max) return false;
    *first = a;
    *last = b;
  }
  return true;
}

#ifndef FL_T4_FULL
TEST(CrashT4, ShortProfile) {
  std::uint64_t first = 0, last = 0;
  ASSERT_TRUE(Range(20, 200, &first, &last)) << "T4_RUNS must be first-last within 1-200";
  RunRange(first, last);
}
#else
TEST(CrashT4, FullProfile) {
  std::uint64_t first = 0, last = 0;
  ASSERT_TRUE(Range(200, 200, &first, &last)) << "T4_RUNS must be first-last within 1-200";
  RunRange(first, last);
}
#endif

}  // namespace
}  // namespace forgetlsm
