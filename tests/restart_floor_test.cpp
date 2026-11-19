// Transaction-time floor after a restart (D3, ADR-9 item 1): after a real reopen the
// next transaction time is greater than every transaction time already stored, even when
// the injected clock reads lower.
//
// EXTEND THIS TEST in every later phase: each new kind of commit (set_retention,
// place_hold, erasure steps, ...) must be run in RecoveredFloorEqualsLastCommittedT, so
// that the scan in Store::Open is proven to cover the transaction time it stores.
#include <gtest/gtest.h>

#include <memory>
#include <string>

#include "engine/clock.h"
#include "engine/failpoint.h"
#include "engine/store.h"
#include "test_util.h"

namespace forgetlsm {
namespace {

using testing::TempDir;

const Day kJan1 = DayFromCivil(2027, 1, 1);

std::unique_ptr<Store> OpenStore(const std::string& path, bool create, const Clock& c, TxTimeSource& t) {
  auto s = Store::Open(path, create, c, t);
  EXPECT_TRUE(s.ok()) << s.status().ToString();
  return s.ok() ? std::move(s).value() : nullptr;
}

TEST(RestartFloor, EmptyDatabaseLeavesTheFloorAlone) {
  TempDir dir("floor");
  SimClock clock(kJan1);
  TxTimeSource tx(clock);
  auto store = OpenStore(dir.sub("db"), true, clock, tx);
  ASSERT_NE(store, nullptr);
  EXPECT_EQ(tx.last(), kNoTxTime);
  auto max = store->ScanMaxTxTime();
  ASSERT_TRUE(max.ok());
  EXPECT_EQ(max.value(), kNoTxTime);
  EXPECT_EQ(tx.next(), MidnightOf(kJan1));
}

// Session 1 commits with the clock at Mar 10 (and several commits within one day, so
// T = previous + 1). Session 2 reopens with a fresh TxTimeSource and a clock set back to
// Jan 1: the next T must still be above everything stored.
TEST(RestartFloor, NextTAfterReopenIsAboveEverythingStoredEvenIfTheClockReadsLower) {
  TempDir dir("floor");
  TxTime last_session1 = 0;
  std::uint64_t rid = 0;
  {
    SimClock clock(kJan1);
    TxTimeSource tx(clock);
    auto store = OpenStore(dir.sub("db"), true, clock, tx);
    ASSERT_NE(store, nullptr);
    rid = store->insert_record("S1", kJan1, "9.2", kJan1 + 180, 0).value();
    ASSERT_TRUE(clock.set_day(DayFromCivil(2027, 3, 10)).ok());
    for (int i = 0; i < 5; ++i) {
      ASSERT_TRUE(store->correct("S1", rid, DayFromCivil(2027, 3, 1) + i, kOpenValidEnd, "9.5").ok());
    }
    ASSERT_TRUE(store->insert_record("S2", kJan1, "x", kJan1, 1).ok());
    last_session1 = tx.last();
    EXPECT_EQ(last_session1, MidnightOf(DayFromCivil(2027, 3, 10)) + 5);
    ASSERT_TRUE(store->Close().ok());
  }
  SimClock early(kJan1);  // reads lower than anything stored
  TxTimeSource tx2(early);
  auto store = OpenStore(dir.sub("db"), false, early, tx2);
  ASSERT_NE(store, nullptr);
  EXPECT_EQ(tx2.last(), last_session1) << "the floor is the last committed T";
  auto r = store->correct("S1", rid, kJan1 + 1, kJan1 + 2, "9.3");
  ASSERT_TRUE(r.ok()) << r.status().ToString();
  const TxTime t = static_cast<TxTime>(r.value().front() >> 8);
  EXPECT_EQ(t, last_session1 + 1);
  // Every stored tx_start and finite tx_end is below the new T, except its own versions.
  auto h = store->history("S1", rid);
  ASSERT_TRUE(h.ok());
  for (const Version& v : h.value()) {
    EXPECT_LE(v.tx_start, t) << FormatVersion(v);
    if (v.tx_end != kOpenTxEnd) {
      EXPECT_LE(v.tx_end, t) << FormatVersion(v);
    }
  }
}

// The scan finds exactly the last committed T after a mixed session (inserts creating
// subjects, inserts into existing subjects, corrections of every size).
TEST(RestartFloor, RecoveredFloorEqualsLastCommittedT) {
  TempDir dir("floor");
  TxTime expected = 0;
  {
    SimClock clock(kJan1);
    TxTimeSource tx(clock);
    auto store = OpenStore(dir.sub("db"), true, clock, tx);
    ASSERT_NE(store, nullptr);
    auto a = store->insert_record("A", kJan1, "a", kJan1, 0).value();
    ASSERT_TRUE(clock.advance_days(3).ok());
    ASSERT_TRUE(store->insert_record("A", kJan1 + 5, "a2", kJan1, 0).ok());
    ASSERT_TRUE(store->correct("A", a, kJan1 + 10, kJan1 + 20, "b").ok());  // 3 versions
    ASSERT_TRUE(store->insert_record("B", kJan1, "b", kJan1, 1).ok());
    expected = tx.last();
    ASSERT_TRUE(store->Close().ok());
  }
  SimClock clock(kJan1);
  TxTimeSource tx(clock);
  auto store = OpenStore(dir.sub("db"), false, clock, tx);
  ASSERT_NE(store, nullptr);
  auto max = store->ScanMaxTxTime();
  ASSERT_TRUE(max.ok());
  EXPECT_EQ(max.value(), expected);
  EXPECT_EQ(tx.last(), expected);
}

// P3a commit types (ADR-10): place_hold stores hold_id = placed_at = T, release_hold
// stores released_at = T, the X entry stores request_id. The floor scan must see each one
// when it is the last stored T.
TEST(RestartFloor, CoversHoldPlacementReleaseAndTheXEntry) {
  for (const char* last : {"place_hold", "release_hold", "x_entry"}) {
    SCOPED_TRACE(last);
    TempDir dir("floor");
    TxTime expected = 0;
    {
      SimClock clock(kJan1);
      TxTimeSource tx(clock);
      auto store = OpenStore(dir.sub("db"), true, clock, tx);
      ASSERT_NE(store, nullptr);
      auto rid = store->insert_record("A", kJan1, "a", kJan1 + 100, 0).value();
      ASSERT_TRUE(store->insert_record("B", kJan1, "b", kJan1, 0).ok());
      auto h = store->place_hold("A", values::HoldScope::kRecord, rid).value();
      expected = tx.last();
      EXPECT_EQ(h, expected);
      if (std::string(last) == "release_hold") {
        ASSERT_TRUE(store->release_hold(h).ok());
        expected = tx.last();
      } else if (std::string(last) == "x_entry") {
        // Prompt 7 sets request_id = T of the request commit; the test helper stores any id.
        expected = tx.next();
        ASSERT_TRUE(store->TestOnlyWriteBlockedEntry("B", expected, values::RequestState::kAccessBlocked).ok());
      }
      ASSERT_TRUE(store->Close().ok());
    }
    SimClock clock(kJan1);
    TxTimeSource tx(clock);
    auto store = OpenStore(dir.sub("db"), false, clock, tx);
    ASSERT_NE(store, nullptr);
    EXPECT_EQ(store->ScanMaxTxTime().value(), expected);
    EXPECT_EQ(tx.last(), expected);
  }
}

// set_retention draws a T but stores none (ADR-10 item 3): the floor after a restart is
// the last STORED T, so it may equal set_retention's T minus one, never more than it.
TEST(RestartFloor, SetRetentionTIsNotStoredSoTheFloorIsTheLastStoredT) {
  TempDir dir("floor");
  TxTime last_stored = 0, retention_t = 0;
  {
    SimClock clock(kJan1);
    TxTimeSource tx(clock);
    auto store = OpenStore(dir.sub("db"), true, clock, tx);
    ASSERT_NE(store, nullptr);
    auto rid = store->insert_record("A", kJan1, "a", kJan1 + 100, 0).value();
    last_stored = tx.last();
    ASSERT_TRUE(store->set_retention("A", rid, kJan1 + 5).ok());
    retention_t = tx.last();
    EXPECT_EQ(retention_t, last_stored + 1);
    ASSERT_TRUE(store->Close().ok());
  }
  SimClock clock(kJan1);
  TxTimeSource tx(clock);
  auto store = OpenStore(dir.sub("db"), false, clock, tx);
  ASSERT_NE(store, nullptr);
  EXPECT_EQ(tx.last(), last_stored);
  // The next commit is above every stored T (the guarantee of ADR-9 item 1).
  auto h = store->place_hold("A", values::HoldScope::kSubject, 0).value();
  EXPECT_GT(h, last_stored);
}

// A floor that is already higher (for example kept by the caller across a reopen) is
// never lowered by the scan.
TEST(RestartFloor, NeverLowersAHigherFloor) {
  TempDir dir("floor");
  SimClock clock(kJan1);
  TxTimeSource tx(clock);
  {
    auto store = OpenStore(dir.sub("db"), true, clock, tx);
    ASSERT_NE(store, nullptr);
    ASSERT_TRUE(store->insert_record("A", kJan1, "a", kJan1, 0).ok());
    ASSERT_TRUE(store->Close().ok());
  }
  const TxTime high = MidnightOf(kJan1 + 400);
  TxTimeSource tx2(clock, high);
  auto store = OpenStore(dir.sub("db"), false, clock, tx2);
  ASSERT_NE(store, nullptr);
  EXPECT_EQ(tx2.last(), high);
}

// P3b commit types (ADR-11 item 1): every Q write stores its T (request_id, per-state
// timestamps, updated_at). The floor scan must find each one when it is the last stored T:
// step 1 alone (a crash before step 2), step 2 POSTPONED, a recheck that rewrites the
// reason, step 2+3 (AUTHORIZED, ACCESS_BLOCKED + X), cancel, resume.
TEST(RestartFloor, CoversEveryErasureCommit) {
  for (const char* last : {"request", "postponed", "reason_change", "blocked", "cancel", "resume",
                           "key_removed", "tombstone"}) {
    SCOPED_TRACE(last);
    const std::string which = last;
    TempDir dir("floor");
    TxTime expected = 0;
    {
      SimClock clock(kJan1);
      TxTimeSource tx(clock);
      auto store = OpenStore(dir.sub("db"), true, clock, tx);
      ASSERT_NE(store, nullptr);
      const bool eligible = which == "blocked" || which == "resume" || which == "key_removed" || which == "tombstone";
      auto rid = store->insert_record("A", kJan1, "a", eligible ? kJan1 : kJan1 + 100, 0).value();
      if (which == "key_removed") {
        // The worker "crashes" just before step 5: the last commit is step 4's.
        failpoint::ArmThrow("erasure.step5.before_write", 1);
        auto id = store->request_erasure("A").value();
        store->WaitForErasureIdle();
        failpoint::DisarmAll();
        EXPECT_TRUE(store->ErasureWorkerCrashed());
        expected = tx.last();
        EXPECT_EQ(store->erasure_status(id).value().q.key_removed_at, expected);
        ASSERT_TRUE(store->Close().ok());
      } else if (which == "request") {
        failpoint::ArmThrow("erasure.step1.after_write", 1);
        EXPECT_THROW((void)store->request_erasure("A"), failpoint::FailpointThrow);
        failpoint::DisarmAll();
        expected = tx.last();
        EXPECT_EQ(store->ListErasureRequests().value().at(0).request_id, expected);
        ASSERT_TRUE(store->Close().ok());
      } else {
        auto id = store->request_erasure("A", which == "resume" ? StopAfter::kBlock : StopAfter::kNone).value();
        store->WaitForErasureIdle();
        if (which == "reason_change") {
          ASSERT_TRUE(store->insert_record("A", kJan1, "b", kJan1 + 200, 0).ok());
          store->WaitForErasureIdle();
          EXPECT_EQ(store->erasure_status(id).value().q.updated_at, tx.last());
        } else if (which == "cancel") {
          ASSERT_TRUE(store->cancel_erasure(id).ok());
        } else if (which == "resume") {
          ASSERT_TRUE(store->resume_erasure(id).ok());
          store->WaitForErasureIdle();
        }
        (void)rid;
        expected = tx.last();
        const auto st = store->erasure_status(id).value();
        EXPECT_EQ(st.q.updated_at, expected) << st.ToString();
        ASSERT_TRUE(store->Close().ok());
      }
    }
    SimClock clock(kJan1);
    TxTimeSource tx(clock);
    auto store = OpenStore(dir.sub("db"), false, clock, tx);
    ASSERT_NE(store, nullptr);
    store->WaitForErasureIdle();
    if (which == "key_removed") {
      // Recovery ran step 5 after the restart at exactly floor + 1.
      const auto all = store->ListErasureRequests().value();
      ASSERT_EQ(all.size(), 1u);
      EXPECT_EQ(all[0].q.tombstoned_at, expected + 1) << all[0].ToString();
      EXPECT_EQ(store->status_by_token(all[0].q.token).value().erased_at, expected + 1) << "M carries the same T";
    } else if (which == "request") {
      // Recovery ran step 2 (POSTPONED) after the restart: its T is exactly the stored
      // request_id + 1, so the floor on open was the request_id (the clock reads lower).
      const auto all = store->ListErasureRequests().value();
      ASSERT_EQ(all.size(), 1u);
      EXPECT_EQ(all[0].q.postponed_at, expected + 1) << all[0].ToString();
    } else {
      EXPECT_EQ(store->ScanMaxTxTime().value(), expected);
      EXPECT_EQ(tx.last(), expected);
    }
  }
}

}  // namespace
}  // namespace forgetlsm
