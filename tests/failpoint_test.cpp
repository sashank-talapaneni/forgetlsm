// Failpoints (engine/failpoint.h): the framework itself, then the store's commit
// failpoints. The store part is the in-process version of T4: an error or exception
// before the commit leaves nothing written; at the commit boundary the operation is
// entirely absent (after_build) or entirely present (after_write), never partial.
// The SIGKILL version of T4 is Prompt 5. Also: pauses show which locks a commit holds.
#include "engine/failpoint.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <future>
#include <random>
#include <string>
#include <thread>

#include "engine/clock.h"
#include "engine/invariants.h"
#include "engine/lock_manager.h"
#include "engine/model.h"
#include "engine/opgen.h"
#include "engine/store.h"
#include "model_driver.h"
#include "state_text.h"
#include "test_util.h"

namespace forgetlsm {
namespace {

using namespace std::chrono_literals;
using testing::StateText;
using testing::TempDir;

const Day kJan1 = DayFromCivil(2027, 1, 1);

// ------------------------------------------------------------ framework ----

class FailpointFramework : public ::testing::Test {
 protected:
  void TearDown() override { failpoint::DisarmAll(); }
};

TEST_F(FailpointFramework, UnarmedHitIsOk) {
  EXPECT_TRUE(failpoint::Hit("fw.none", 0).ok());
  EXPECT_EQ(failpoint::HitCount("fw.none"), 0);
}

TEST_F(FailpointFramework, ErrorFiresTheGivenNumberOfTimesAndCountsHits) {
  failpoint::ArmError("fw.err", Status::Error("boom"), 2);
  EXPECT_EQ(failpoint::Hit("fw.err", 0), Status::Error("boom"));
  EXPECT_EQ(failpoint::Hit("fw.err", 0), Status::Error("boom"));
  EXPECT_TRUE(failpoint::Hit("fw.err", 0).ok());
  EXPECT_EQ(failpoint::HitCount("fw.err"), 3);
  failpoint::Disarm("fw.err");
  EXPECT_TRUE(failpoint::Hit("fw.err", 0).ok());
  EXPECT_TRUE(failpoint::Hit("fw.other", 0).ok());
}

TEST_F(FailpointFramework, ThrowAndCallback) {
  failpoint::ArmThrow("fw.throw", 1);
  EXPECT_THROW(failpoint::Hit("fw.throw", 0), failpoint::FailpointThrow);
  EXPECT_NO_THROW(failpoint::Hit("fw.throw", 0));
  std::int64_t seen = 0;
  failpoint::ArmCallback("fw.cb", [&](std::int64_t c) { seen = c; });
  EXPECT_TRUE(failpoint::Hit("fw.cb", 42).ok());
  EXPECT_EQ(seen, 42);
}

TEST_F(FailpointFramework, PauseBlocksUntilRelease) {
  failpoint::ArmPause("fw.pause");
  std::atomic<bool> done{false};
  std::thread t([&] {
    EXPECT_TRUE(failpoint::Hit("fw.pause", 0).ok());
    done = true;
  });
  ASSERT_TRUE(failpoint::WaitUntilPaused("fw.pause"));
  std::this_thread::sleep_for(100ms);
  EXPECT_FALSE(done.load());
  failpoint::Release("fw.pause");
  t.join();
  EXPECT_TRUE(done.load());
}

#ifdef FL_FAILPOINTS

// ---------------------------------------------------------------- store ----

// A store and a reference model with frozen clocks. The model is updated only with
// what the store is expected to hold, so after every step the two must be identical.
class StoreFailpointTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_TRUE(dir.ok());
    auto s = Store::Open(dir.sub("db"), true, clock, tx);
    ASSERT_TRUE(s.ok()) << s.status().ToString();
    store = std::move(s).value();
  }
  void TearDown() override { failpoint::DisarmAll(); }

  void ExpectSame(const std::string& where) {
    EXPECT_EQ(StateText(*store), StateText(model)) << where;
    EXPECT_EQ(tx.last(), mtx.last()) << where << ": transaction time sources differ";
    Status inv = checker.Check(*store);
    EXPECT_TRUE(inv.ok()) << where << ": " << inv.ToString();
  }
  std::uint64_t InsertBoth(const std::string& ext, Day from, const std::string& p) {
    auto a = store->insert_record(ext, from, p, kJan1 + 100, 0);
    auto b = model.insert_record(ext, from, p, kJan1 + 100, 0);
    EXPECT_TRUE(a.ok() && b.ok());
    EXPECT_EQ(a.value(), b.value());
    return a.value();
  }

  TempDir dir{"fp"};
  SimClock clock{kJan1};
  TxTimeSource tx{clock};
  std::unique_ptr<Store> store;
  SimClock mclock{kJan1};
  TxTimeSource mtx{mclock};
  ReferenceModel model{mclock, mtx};
  StoreInvariantChecker checker;
};

const Status kInjected = Status::Error("injected failure");

TEST_F(StoreFailpointTest, ErrorBeforeBuildWritesNothingAndDrawsNoT) {
  const std::uint64_t rid = InsertBoth("S1", kJan1, "A");
  ExpectSame("setup");
  failpoint::ArmError("correct.before_build", kInjected, 1);
  EXPECT_EQ(store->correct("S1", rid, kJan1 + 5, kJan1 + 9, "B").status(), kInjected);
  ExpectSame("after failed correct");
  failpoint::ArmError("insert.before_build", kInjected, 2);
  EXPECT_EQ(store->insert_record("S1", kJan1, "C", kJan1, 0).status(), kInjected);   // existing subject
  EXPECT_EQ(store->insert_record("NEW", kJan1, "D", kJan1, 0).status(), kInjected);  // new subject: none created
  ExpectSame("after failed inserts");
  // Locks were released: the same operations now succeed.
  ASSERT_TRUE(store->correct("S1", rid, kJan1 + 5, kJan1 + 9, "B").ok());
  ASSERT_TRUE(model.correct("S1", rid, kJan1 + 5, kJan1 + 9, "B").ok());
  InsertBoth("NEW", kJan1, "D");
  ExpectSame("after retries");
}

TEST_F(StoreFailpointTest, ErrorAfterBuildWritesNothingAndUsesUpT) {
  const std::uint64_t rid = InsertBoth("S1", kJan1, "A");
  failpoint::ArmError("correct.after_build", kInjected, 1);
  EXPECT_EQ(store->correct("S1", rid, kJan1 + 5, kJan1 + 9, "B").status(), kInjected);
  mtx.next();  // the store drew T before failing: a gap in transaction times (D3 allows it)
  ExpectSame("after failed correct");
  failpoint::ArmError("insert.after_build", kInjected, 1);
  EXPECT_EQ(store->insert_record("NEW", kJan1, "D", kJan1, 0).status(), kInjected);
  mtx.next();
  ExpectSame("after failed insert");
  InsertBoth("NEW", kJan1, "D");
  ExpectSame("after retry");
}

TEST_F(StoreFailpointTest, ErrorAfterWriteLeavesTheCommitEntirelyPresent) {
  const std::uint64_t rid = InsertBoth("S1", kJan1, "A");
  failpoint::ArmError("correct.after_write", kInjected, 1);
  EXPECT_EQ(store->correct("S1", rid, kJan1 + 5, kJan1 + 9, "B").status(), kInjected);
  ASSERT_TRUE(model.correct("S1", rid, kJan1 + 5, kJan1 + 9, "B").ok());  // the write happened
  ExpectSame("after correct failing after the write");
  failpoint::ArmError("insert.after_write", kInjected, 1);
  EXPECT_EQ(store->insert_record("NEW", kJan1, "D", kJan1 + 100, 0).status(), kInjected);
  ASSERT_TRUE(model.insert_record("NEW", kJan1, "D", kJan1 + 100, 0).ok());
  ExpectSame("after insert failing after the write");
}

TEST_F(StoreFailpointTest, ExceptionsReleaseLocksAndWriteNothing) {
  const std::uint64_t rid = InsertBoth("S1", kJan1, "A");
  failpoint::ArmThrow("correct.before_build", 1);
  EXPECT_THROW(store->correct("S1", rid, kJan1 + 5, kJan1 + 9, "B"), failpoint::FailpointThrow);
  failpoint::ArmThrow("correct.after_build", 1);
  EXPECT_THROW(store->correct("S1", rid, kJan1 + 5, kJan1 + 9, "B"), failpoint::FailpointThrow);
  mtx.next();
  failpoint::ArmThrow("insert.after_build", 1);
  EXPECT_THROW(store->insert_record("S1", kJan1, "C", kJan1, 0), failpoint::FailpointThrow);
  mtx.next();
  ExpectSame("after exceptions");
  // Subject stripe, external-ID stripe and commit mutex are free again (else this hangs).
  ASSERT_TRUE(store->correct("S1", rid, kJan1 + 5, kJan1 + 9, "B").ok());
  ASSERT_TRUE(model.correct("S1", rid, kJan1 + 5, kJan1 + 9, "B").ok());
  InsertBoth("S1", kJan1 + 3, "C");
  ExpectSame("after retries");
}

// In-process T4: a random failure (error or exception) at a random commit failpoint of
// a random operation; after every operation the store equals the model, which holds the
// operation entirely (after_write, or no failure) or not at all (before_build,
// after_build), and I1-I4 hold.
TEST_F(StoreFailpointTest, RandomFailuresAtCommitBoundaryAreAllOrNothing) {
  ModelDriver driver(mclock, model);
  OpGenerator gen(4);
  std::mt19937_64 rng(4);
  const char* stages[] = {"before_build", "after_build", "after_write"};
  int fired[3] = {0, 0, 0};
  int none = 0;
  for (int i = 0; i < 400 && !HasFailure(); ++i) {
    GenOp op = gen.next();
    const std::string where = "op " + op.ToString();
    if (op.kind == OpKind::kAdvanceClock) {
      ASSERT_EQ(clock.advance_days(op.days), mclock.advance_days(op.days));
      continue;
    }
    const std::string kind = op.kind == OpKind::kInsert ? "insert" : "correct";
    const int choice = static_cast<int>(rng() % 4);  // 3 = no failpoint
    const bool use_throw = rng() % 2 == 0;
    std::string name;
    if (choice < 3) {
      name = kind + "." + stages[choice];
      // An exception after the write would hide the result; use an error there.
      if (use_throw && choice != 2) {
        failpoint::ArmThrow(name, 1);
      } else {
        failpoint::ArmError(name, kInjected, 1);
      }
    }
    Status st;
    std::vector<std::uint64_t> ids;
    bool threw = false;
    try {
      if (op.kind == OpKind::kInsert) {
        auto r = store->insert_record(op.external_id, op.valid_from, op.payload, op.retention_until,
                                      op.policy_class);
        st = r.status();
        if (r.ok()) ids = {r.value()};
      } else {
        auto r = store->correct(op.external_id, driver.RecordId(op.record_ref), op.valid_from,
                                op.valid_to, op.payload);
        st = r.status();
        if (r.ok()) ids = r.value();
      }
    } catch (const failpoint::FailpointThrow&) {
      threw = true;
    }
    const bool hit = !name.empty() && failpoint::HitCount(name) > 0;
    failpoint::DisarmAll();
    if (!hit) {  // no failpoint, or the operation failed validation before reaching it
      ASSERT_FALSE(threw) << where;
      OpOutcome m = driver.Apply(op);
      ASSERT_EQ(st, m.status) << where;
      ASSERT_EQ(ids, m.ids) << where;
      ++none;
    } else {
      ASSERT_TRUE(threw || st == kInjected) << where << " => " << st.ToString();
      ++fired[choice];
      if (choice == 1) mtx.next();  // after_build: T used up, nothing written
      if (choice == 2) driver.Apply(op);  // after_write: entirely present
    }
    ExpectSame(where + (hit ? " with failure at " + name : ""));
  }
  for (int s = 0; s < 3; ++s) EXPECT_GT(fired[s], 10) << stages[s];
  std::printf("in-process T4: failures fired before_build=%d after_build=%d after_write=%d, "
              "operations without a failure=%d\n", fired[0], fired[1], fired[2], none);
}

// ----------------------------------------------------- pauses and locks ----

// Runs f on another thread; done() says whether it finished within `wait`.
template <typename F>
struct Async {
  explicit Async(F f) : fut(std::async(std::launch::async, std::move(f))) {}
  bool done(std::chrono::milliseconds wait) { return fut.wait_for(wait) == std::future_status::ready; }
  std::future<decltype(std::declval<F>()())> fut;
};
template <typename F>
Async<F> RunAsync(F f) { return Async<F>(std::move(f)); }

class PauseTest : public StoreFailpointTest {
 protected:
  // Two subjects whose tokens fall on different subject stripes.
  void SetUp() override {
    StoreFailpointTest::SetUp();
    r1 = InsertBoth("S1", kJan1, "A");
    for (int i = 0;; ++i) {
      other = "S2-" + std::to_string(i);
      r2 = InsertBoth(other, kJan1, "B");
      if (Stripe("S1") != Stripe(other)) break;
    }
  }
  std::size_t Stripe(const std::string& ext) {
    auto dump = store->DumpAll();
    if (!dump.ok()) return LockManager::kStripes;
    for (const auto& d : dump.value()) {
      if (d.external_id == ext) return LockManager::SubjectStripe(d.token);
    }
    return LockManager::kStripes;
  }
  std::uint64_t r1 = 0, r2 = 0;
  std::string other;
};

TEST_F(PauseTest, PauseBeforeBuildHoldsOnlyThatSubjectsStripe) {
  failpoint::ArmPause("correct.before_build");
  auto writer = RunAsync([&] { return store->correct("S1", r1, kJan1 + 5, kJan1 + 9, "X").status(); });
  ASSERT_TRUE(failpoint::WaitUntilPaused("correct.before_build"));
  // Another subject: reads and writes go ahead (no commit mutex held yet).
  auto other_read = RunAsync([&] { return store->history(other, r2).status(); });
  EXPECT_TRUE(other_read.done(5000ms));
  auto other_insert = RunAsync([&] { return store->insert_record(other, kJan1, "Y", kJan1, 0).status(); });
  EXPECT_TRUE(other_insert.done(5000ms));
  // The same subject: a read (shared) and an insert (exclusive) wait for the writer.
  auto same_read = RunAsync([&] { return store->history("S1", r1).status(); });
  auto same_insert = RunAsync([&] { return store->insert_record("S1", kJan1, "Z", kJan1, 0).status(); });
  EXPECT_FALSE(same_read.done(300ms));
  EXPECT_FALSE(same_insert.done(0ms));
  failpoint::Release("correct.before_build");
  EXPECT_TRUE(writer.fut.get().ok());
  EXPECT_TRUE(same_read.fut.get().ok());
  EXPECT_TRUE(same_insert.fut.get().ok());
  EXPECT_TRUE(other_read.fut.get().ok());
  EXPECT_TRUE(other_insert.fut.get().ok());
  EXPECT_TRUE(checker.Check(*store).ok());
}

TEST_F(PauseTest, PauseAfterBuildHoldsTheCommitMutexButNotReads) {
  failpoint::ArmPause("correct.after_build");
  auto writer = RunAsync([&] { return store->correct("S1", r1, kJan1 + 5, kJan1 + 9, "X"); });
  ASSERT_TRUE(failpoint::WaitUntilPaused("correct.after_build"));
  // Reads of another subject never take the commit mutex.
  auto other_read = RunAsync([&] { return store->history(other, r2).status(); });
  EXPECT_TRUE(other_read.done(5000ms));
  // A write on another subject waits for the commit mutex.
  auto other_insert = RunAsync([&] { return store->insert_record(other, kJan1, "Y", kJan1, 0); });
  EXPECT_FALSE(other_insert.done(300ms));
  failpoint::Release("correct.after_build");
  auto w = writer.fut.get();
  auto o = other_insert.fut.get();
  ASSERT_TRUE(w.ok() && o.ok());
  // The paused commit drew its T first, so it is earlier in commit order.
  EXPECT_LT(w.value().front() >> 8, o.value() >> 8);
  EXPECT_TRUE(other_read.fut.get().ok());
  EXPECT_TRUE(checker.Check(*store).ok());
}

#endif  // FL_FAILPOINTS

}  // namespace
}  // namespace forgetlsm
