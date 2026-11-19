// Cleanup scheduler, configurations C and D (P5a, Prompt 10; spec sections 6-7, D13-D15;
// ADR-14). T19 scheduler order and budget, T20 coalescing rule, DEADLINE_MISSED, failed
// check retry with NEEDS_ATTENTION, recovery of CLEANUP_PENDING after a restart.
#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "engine/failpoint.h"
#include "engine/store.h"
#include "test_util.h"

namespace forgetlsm {
namespace {

using testing::TempDir;
using values::RequestState;

const Day kJan1 = DayFromCivil(2027, 1, 1);
const Day kJul1 = DayFromCivil(2027, 7, 1);
constexpr std::int64_t kSec = 1'000'000;
constexpr std::int64_t kBase = 1'800'000'000'000'000;  // real us, injected

// A store whose real time (D13 deadlines, coalescing window) is a test-controlled value.
struct Fixture {
  explicit Fixture(bool encrypt, int budget = 1, bool coalesce = false) : dir("cl"), clock(kJul1), tx(clock) {
    options.encrypt = encrypt;
    if (encrypt) options.keys_dir = dir.sub("keys");
    options.cleanup = CleanupMode::kPrioritized;
    options.cleanup_budget = budget;
    options.coalesce = coalesce;
    options.cleanup_retry_ms = 20;
    options.real_time_us = [this] { return now.load(); };
  }
  void Open() {
    auto s = Store::Open(dir.sub("db"), true, clock, tx, nullptr, options);
    ASSERT_TRUE(s.ok()) << s.status().ToString();
    store = std::move(s).value();
  }
  // One subject with retention expired; returns its request (authorized at real time t).
  // External IDs are distinctive (the WAL scan searches their bytes, D22): "A" -> "SUBJECT-A-0001".
  std::int64_t EraseAt(const std::string& name, std::int64_t t, std::size_t payload = 64) {
    const std::string ext = "SUBJECT-" + name + "-0001";
    now = t;
    EXPECT_TRUE(store->insert_record(ext, kJan1, std::string(payload, 'p'), kJan1, 0).ok());
    auto id = store->request_erasure(ext);
    EXPECT_TRUE(id.ok());
    // Wait for steps 2-5 only (the scheduler may be paused).
    for (int i = 0; i < 2000; ++i) {
      auto st = store->erasure_status(id.value());
      if (st.ok() && st.value().q.state >= RequestState::kCleanupPending) break;
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return id.value();
  }
  RequestState StateOf(std::int64_t id) const { return store->erasure_status(id).value().q.state; }

  TempDir dir;
  SimClock clock;
  TxTimeSource tx;
  StoreOptions options;
  std::atomic<std::int64_t> now{kBase};
  std::unique_ptr<Store> store;
};

// ----------------------------------------------------------------- T19 ----

// Jobs with deadlines d1 < d2 < d3 and one tie, queued in another order; budget 1 then 2.
TEST(T19, EarliestDeadlineFirstTiesByOlderAuthorizationNeverMoreThanBJobs) {
  for (bool encrypt : {false, true}) {   // C and D
    for (int budget : {1, 2}) {
      SCOPED_TRACE(std::string(encrypt ? "D" : "C") + " B=" + std::to_string(budget));
      Fixture f(encrypt, budget);
      f.Open();
      f.store->SetCleanupPaused(true);
      // Authorized in the order a, b, c, d; deadlines: b < c = d < a (c and d tie; c older).
      const std::int64_t a = f.EraseAt("A", kBase + 30 * kSec);
      const std::int64_t b = f.EraseAt("B", kBase + 10 * kSec);
      const std::int64_t c = f.EraseAt("C", kBase + 20 * kSec);
      const std::int64_t d = f.EraseAt("D", kBase + 20 * kSec);
      ASSERT_LT(f.store->erasure_status(c).value().q.authorized_at, f.store->erasure_status(d).value().q.authorized_at);
      for (std::int64_t id : {a, b, c, d}) ASSERT_EQ(f.StateOf(id), RequestState::kCleanupPending);
      std::mutex mu;
      int running = 0, max_running = 0;
      failpoint::ArmCallback("cleanup.job_start", [&](std::int64_t) {
        {
          std::lock_guard<std::mutex> g(mu);
          max_running = std::max(max_running, ++running);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(40));  // let jobs overlap
        std::lock_guard<std::mutex> g(mu);
        --running;
      });
      f.now = kBase + 12 * kSec;  // before every deadline (b's is kBase + 15 s)
      f.store->SetCleanupPaused(false);
      f.store->WaitForErasureIdle();
      failpoint::DisarmAll();
      const CleanupStats st = f.store->cleanup_stats();
      EXPECT_EQ(st.start_order, (std::vector<std::int64_t>{b, c, d, a})) << "EDF, tie by older authorized_at";
      EXPECT_LE(st.max_running, budget) << "never more than B jobs";
      EXPECT_LE(max_running, budget);
      if (budget == 2) { EXPECT_EQ(st.max_running, 2) << "two jobs did run at once"; }
      EXPECT_EQ(st.deadline_missed, 0u);
      for (std::int64_t id : {a, b, c, d}) {
        EXPECT_EQ(f.StateOf(id), RequestState::kCompleted);
        auto fc = f.store->last_file_check(id);
        ASSERT_TRUE(fc.has_value());
        EXPECT_TRUE(fc->passed()) << fc->ToString();
        EXPECT_TRUE(fc->external_id_checked);
        EXPECT_GT(fc->files_scanned, 0u);
      }
      std::printf("  T19 %s B=%d: order b c d a, max running %d\n", encrypt ? "D" : "C", budget, st.max_running);
    }
  }
}

TEST(Cleanup, DeadlineMissedIsCountedWithTheLateness) {
  Fixture f(true);
  f.Open();
  f.store->SetCleanupPaused(true);
  const std::int64_t id = f.EraseAt("A", kBase);
  const std::int64_t deadline = f.store->erasure_status(id).value().q.deadline;
  ASSERT_EQ(deadline, kBase + 5 * kSec) << "D13: authorization + 5 s";
  f.now = deadline + 2 * kSec;
  f.store->SetCleanupPaused(false);
  f.store->WaitForErasureIdle();
  EXPECT_EQ(f.StateOf(id), RequestState::kCompleted) << "a miss is logged, not fatal (D13)";
  const CleanupStats st = f.store->cleanup_stats();
  EXPECT_EQ(st.deadline_missed, 1u);
  EXPECT_EQ(st.last_lateness_us, 2 * kSec);
}

// ----------------------------------------------------------------- T20 ----

TEST(T20, CoalescingMergesBelowTheSizeLimitAndNotAbove) {
  for (bool encrypt : {false, true}) {
    SCOPED_TRACE(encrypt ? "D" : "C");
    // Below the limit (default 128 MiB): one merged CompactRange per column family.
    {
      Fixture f(encrypt, 1, true);
      f.Open();
      f.store->SetCleanupPaused(true);
      const std::int64_t a = f.EraseAt("A", kBase);            // deadline +5 s
      const std::int64_t b = f.EraseAt("B", kBase + 2 * kSec);  // deadline +7 s: 2 s apart
      f.now = kBase + 3 * kSec;  // both deadlines within the next 5 s
      f.store->SetCleanupPaused(false);
      f.store->WaitForErasureIdle();
      const CleanupStats st = f.store->cleanup_stats();
      EXPECT_EQ(st.merged_groups, 1u);
      ASSERT_EQ(st.merged.size(), 1u);
      EXPECT_EQ(st.merged[0], (std::vector<std::int64_t>{a, b}));
      EXPECT_EQ(st.groups_started, 1u);
      EXPECT_EQ(st.compact_range_calls, 3u) << "one span per column family (versions, subject_index, policy_state)";
      EXPECT_EQ(f.StateOf(a), RequestState::kCompleted);
      EXPECT_EQ(f.StateOf(b), RequestState::kCompleted);
    }
    // Above the limit: separate jobs in deadline order (the limit is scaled down to 64 KiB
    // so the test needs about 1 MiB of data, ADR-14 item 6).
    {
      Fixture f(encrypt, 1, true);
      f.options.coalesce_max_bytes = 64 << 10;
      f.Open();
      f.store->SetCleanupPaused(true);
      const std::int64_t a = f.EraseAt("A", kBase, 512 << 10);
      const std::int64_t b = f.EraseAt("B", kBase + 2 * kSec, 512 << 10);
      f.now = kBase + 3 * kSec;
      f.store->SetCleanupPaused(false);
      f.store->WaitForErasureIdle();
      const CleanupStats st = f.store->cleanup_stats();
      EXPECT_EQ(st.merged_groups, 0u);
      EXPECT_EQ(st.groups_started, 2u);
      EXPECT_EQ(st.start_order, (std::vector<std::int64_t>{a, b}));
      EXPECT_EQ(st.compact_range_calls, 12u) << "six ranges per job";
      EXPECT_EQ(f.StateOf(a), RequestState::kCompleted);
      EXPECT_EQ(f.StateOf(b), RequestState::kCompleted);
    }
  }
}

TEST(T20, CoalescingNeedsTwoDeadlinesInsideTheWindowAndIsOffByDefault) {
  {
    Fixture f(false, 1, true);
    f.Open();
    f.store->SetCleanupPaused(true);
    (void)f.EraseAt("A", kBase);             // deadline +5 s
    (void)f.EraseAt("B", kBase + 20 * kSec);  // deadline +25 s: outside the window
    f.now = kBase + 3 * kSec;
    f.store->SetCleanupPaused(false);
    f.store->WaitForErasureIdle();
    EXPECT_EQ(f.store->cleanup_stats().merged_groups, 0u);
    EXPECT_EQ(f.store->cleanup_stats().groups_started, 2u);
  }
  {
    Fixture f(false);  // flag off
    f.Open();
    f.store->SetCleanupPaused(true);
    (void)f.EraseAt("A", kBase);
    (void)f.EraseAt("B", kBase + 2 * kSec);
    f.now = kBase + 3 * kSec;
    f.store->SetCleanupPaused(false);
    f.store->WaitForErasureIdle();
    EXPECT_EQ(f.store->cleanup_stats().merged_groups, 0u);
    EXPECT_EQ(f.store->cleanup_stats().groups_started, 2u);
  }
}

// --------------------------------------------------- failed check, retry ----

TEST(Cleanup, FailedCheckStaysPendingCountsAttemptsSetsNeedsAttentionThenCompletes) {
  Fixture f(true);
  f.options.cleanup_max_attempts = 3;
  f.Open();
  // A flushed copy first, so the skipped compaction leaves SST entries behind.
  ASSERT_TRUE(f.store->insert_record("SUBJECT-A-0001", kJan1, "CGPA=9.2", kJan1, 0).ok());
  ASSERT_TRUE(f.store->db().raw()->Flush(rocksdb::FlushOptions()).ok());
  ASSERT_TRUE(f.store->db().raw()->Flush(rocksdb::FlushOptions(), f.store->db().versions()).ok());
  failpoint::ArmError("cleanup.skip_compaction", Status::Error("skip"));
  auto id = f.store->request_erasure("SUBJECT-A-0001").value();
  for (int i = 0; i < 400 && f.store->erasure_status(id).value().q.attempt < 4; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  const ErasureStatus st = f.store->erasure_status(id).value();
  EXPECT_EQ(st.q.state, RequestState::kCleanupPending);
  EXPECT_GE(st.q.attempt, 3u);
  EXPECT_TRUE(st.q.needs_attention) << "after cleanup_max_attempts failed checks";
  auto fc = f.store->last_file_check(id);
  ASSERT_TRUE(fc.has_value());
  EXPECT_TRUE(fc->outcome == FileCheckOutcome::kSstHits || fc->outcome == FileCheckOutcome::kWalHits)
      << fc->ToString();
  EXPECT_GT(f.store->cleanup_stats().checks_failed, 2u);
  failpoint::DisarmAll();
  f.store->WaitForErasureIdle();
  EXPECT_EQ(f.StateOf(id), RequestState::kCompleted) << "retries continue; the next real cleanup passes";
  EXPECT_TRUE(f.store->last_file_check(id)->passed());
}

// --------------------------------------------------------------- recovery ----

TEST(Cleanup, PendingJobIsRequeuedAfterARestartWithoutTheExternalId) {
  Fixture f(true);
  f.Open();
  f.store->SetCleanupPaused(true);
  const std::int64_t id = f.EraseAt("A", kBase);
  ASSERT_EQ(f.StateOf(id), RequestState::kCleanupPending);
  ASSERT_TRUE(f.store->Close().ok());
  f.store.reset();
  f.Open();
  f.store->WaitForErasureIdle();
  EXPECT_EQ(f.StateOf(id), RequestState::kCompleted);
  auto fc = f.store->last_file_check(id);
  ASSERT_TRUE(fc.has_value());
  EXPECT_FALSE(fc->external_id_checked) << "D22: the external ID is gone after a restart past step 5";
  EXPECT_EQ(f.store->status_by_token(f.store->erasure_status(id).value().q.token).value().state,
            RequestState::kCompleted) << "X follows Q";
}

TEST(Cleanup, BackgroundModeRunsNoJob) {
  for (bool encrypt : {false, true}) {  // A and B
    Fixture f(encrypt);
    f.options.cleanup = CleanupMode::kBackground;
    f.Open();
    const std::int64_t id = f.EraseAt("A", kBase);
    f.store->WaitForErasureIdle();
    EXPECT_EQ(f.StateOf(id), RequestState::kCleanupPending) << "the poller (Prompt 12) completes A and B";
    EXPECT_EQ(f.store->cleanup_stats().groups_started, 0u);
  }
}

}  // namespace
}  // namespace forgetlsm
