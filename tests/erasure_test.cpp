// Erasure request persistence, steps 1-3, postponement and recheck, cancel, stop_after /
// resume, recovery (P3b, Prompt 7; spec sections 5, 6, 9; ADR-1, ADR-10, ADR-11).
//
//   T5  through request_erasure: stored Q reason, recheck at retention_until - 1 and at
//       retention_until, hold only, release_hold authorizes. (Key-file part: P4.)
//   T6  through request_erasure: whole subject POSTPONED; no version, index or policy entry
//       changes (only the new Q entry appears). (Key-file part: P4.)
//   T16 retention boundary: postponed the day before, authorized on the day.
//   T21 stop_after=block: paused at ACCESS_BLOCKED across a restart, reads ERASED, writes
//       SUBJECT_ERASING; resume clears the pause. (Key file and COMPLETED: P4-P6.)
//   Restart in the middle of each of steps 1-3 (failpoint throw = simulated crash).
//   Concurrent reads and writes while a request runs (FL_JOBS threads).
#include <gtest/gtest.h>
#include <rocksdb/db.h>

#include <atomic>
#include <chrono>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "engine/clock.h"
#include "engine/failpoint.h"
#include "engine/invariants.h"
#include "engine/store.h"
#include "test_util.h"

namespace forgetlsm {
namespace {

using testing::TempDir;
using values::HoldScope;
using values::RequestState;

const Day kJan1 = DayFromCivil(2027, 1, 1);
const Day kMar1 = DayFromCivil(2027, 3, 1);
const Day kMar5 = DayFromCivil(2027, 3, 5);
const Day kMar10 = DayFromCivil(2027, 3, 10);
const Day kMar15 = DayFromCivil(2027, 3, 15);
const Day kMar31 = DayFromCivil(2027, 3, 31);
const Day kJun1 = DayFromCivil(2027, 6, 1);
const Day kJun30 = DayFromCivil(2027, 6, 30);
const Day kJul1 = DayFromCivil(2027, 7, 1);
constexpr std::int64_t kFixedRealTime = 1'800'000'000'000'000;  // injected real time (D13)

StoreOptions TestOptions() {
  StoreOptions o;
  o.real_time_us = [] { return kFixedRealTime; };
  o.step_retry_ms = 20;
  return o;
}

std::unique_ptr<Store> OpenStore(const std::string& path, bool create, const Clock& c, TxTimeSource& t) {
  auto s = Store::Open(path, create, c, t, nullptr, TestOptions());
  EXPECT_TRUE(s.ok()) << s.status().ToString();
  return s.ok() ? std::move(s).value() : nullptr;
}

ErasureStatus StatusOf(const Store& store, std::int64_t id) {
  auto s = store.erasure_status(id);
  EXPECT_TRUE(s.ok()) << s.status().ToString();
  return s.ok() ? s.value() : ErasureStatus{};
}

// Every key and value of every column family, read with RocksDB directly (read-only).
std::map<std::string, std::map<std::string, std::string>> RawDump(const std::string& path) {
  std::map<std::string, std::map<std::string, std::string>> out;
  std::vector<std::string> names;
  EXPECT_TRUE(rocksdb::DB::ListColumnFamilies(rocksdb::DBOptions(), path, &names).ok());
  std::vector<rocksdb::ColumnFamilyDescriptor> cfs;
  for (const auto& n : names) cfs.emplace_back(n, rocksdb::ColumnFamilyOptions());
  std::vector<rocksdb::ColumnFamilyHandle*> handles;
  rocksdb::DB* db = nullptr;
  rocksdb::Status s = rocksdb::DB::OpenForReadOnly(rocksdb::DBOptions(), path, cfs, &handles, &db);
  EXPECT_TRUE(s.ok()) << s.ToString();
  if (!s.ok()) return out;
  for (std::size_t i = 0; i < handles.size(); ++i) {
    std::unique_ptr<rocksdb::Iterator> it(db->NewIterator(rocksdb::ReadOptions(), handles[i]));
    for (it->SeekToFirst(); it->Valid(); it->Next()) out[names[i]][it->key().ToString()] = it->value().ToString();
  }
  for (auto* h : handles) db->DestroyColumnFamilyHandle(h);
  delete db;
  return out;
}

void ExpectReadsErased(const Store& store, const std::string& ext, std::uint64_t rid) {
  const TxTime k = MidnightOf(kMar10) + 100;
  EXPECT_EQ(store.read_current(ext, rid).status().code(), Code::kErased);
  EXPECT_EQ(store.read_valid_at(ext, rid, kMar5).status().code(), Code::kErased);
  EXPECT_EQ(store.read_known_at(ext, rid, k).status().code(), Code::kErased);
  EXPECT_EQ(store.read_bitemporal(ext, rid, kMar5, MidnightOf(kMar5) + 1).status().code(), Code::kErased);
  EXPECT_EQ(store.read_bitemporal(ext, rid, kMar5, k).status().code(), Code::kErased);
  EXPECT_EQ(store.history(ext, rid).status().code(), Code::kErased);
}

// Where an authorized request rests after WaitForErasureIdle: since Prompt 9 the worker
// runs steps 4-5 too, and CLEANUP_PENDING waits for the cleanup scheduler (Prompt 10).
const RequestState kRest = RequestState::kCompleted;  // default config: prioritized cleanup (Prompt 10)

// After the tombstone (step 5) the external ID no longer resolves: every read by external
// ID is NOT_FOUND (spec section 3), never payload.
void ExpectGone(const Store& store, const std::string& ext, std::uint64_t rid) {
  const TxTime k = MidnightOf(kMar10) + 100;
  EXPECT_EQ(store.read_current(ext, rid).status().code(), Code::kNotFound);
  EXPECT_EQ(store.read_valid_at(ext, rid, kMar5).status().code(), Code::kNotFound);
  EXPECT_EQ(store.read_known_at(ext, rid, k).status().code(), Code::kNotFound);
  EXPECT_EQ(store.read_bitemporal(ext, rid, kMar5, k).status().code(), Code::kNotFound);
  EXPECT_EQ(store.history(ext, rid).status().code(), Code::kNotFound);
}

// ---------------------------------------------------------------- step 1 ----

TEST(ErasureRequest, EligibleSubjectGoesThroughStepsOneToThree) {
  TempDir dir("er");
  SimClock clock(kJan1);
  TxTimeSource tx(clock);
  auto store = OpenStore(dir.sub("db"), true, clock, tx);
  ASSERT_NE(store, nullptr);
  auto rid = store->insert_record("S1", kJan1, "9.2", kJan1, 0).value();
  ASSERT_TRUE(store->insert_record("S2", kJan1, "7.0", kJan1, 0).ok());
  auto id = store->request_erasure("S1");
  ASSERT_TRUE(id.ok()) << id.status().ToString();
  store->WaitForErasureIdle();
  const ErasureStatus st = StatusOf(*store, id.value());
  std::printf("  %s\n", st.ToString().c_str());
  EXPECT_EQ(st.q.state, kRest);
  EXPECT_EQ(st.q.requested_at, id.value()) << "request_id = T of the request commit";
  EXPECT_EQ(st.q.postponed_at, kNoTxTime);
  EXPECT_EQ(st.q.authorized_at, id.value() + 1) << "step 2: its own commit";
  EXPECT_EQ(st.q.blocked_at, id.value() + 2) << "step 3: its own commit, same lock hold";
  EXPECT_EQ(st.q.key_removed_at, id.value() + 3) << "step 4";
  EXPECT_EQ(st.q.tombstoned_at, id.value() + 4) << "step 5";
  EXPECT_EQ(st.q.completed_at, id.value() + 5) << "step 7 (prioritized cleanup, file check passed)";
  EXPECT_EQ(st.q.updated_at, st.q.completed_at);
  EXPECT_EQ(st.q.deadline, kFixedRealTime + 5'000'000) << "real time at authorization + D_cleanup (D13)";
  EXPECT_TRUE(st.q.blockers.empty());
  EXPECT_EQ(st.q.recheck_day, kOpenValidEnd);
  EXPECT_EQ(tx.last(), st.q.completed_at) << "six commits (steps 1-5 and 7), six T";
  auto d = store->DumpAll().value();
  ASSERT_EQ(d.size(), 1u) << "S1's E and S entries are gone";
  EXPECT_EQ(d[0].external_id, "S2");
  EXPECT_FALSE(d[0].blocked.has_value());
  auto ts = store->status_by_token(st.q.token);
  ASSERT_TRUE(ts.ok());
  EXPECT_EQ(ts.value().kind, TokenStatus::Kind::kErased);
  EXPECT_EQ(ts.value().request_id, id.value());
  EXPECT_EQ(ts.value().state, kRest) << "the X entry follows the request state";
  EXPECT_EQ(ts.value().erased_at, st.q.tombstoned_at);
  ExpectGone(*store, "S1", rid);
  EXPECT_EQ(store->correct("S1", rid, kJan1, kOpenValidEnd, "x").status().code(), Code::kNotFound);
  // The subject no longer resolves, so a new request is NOT_FOUND and writes nothing.
  const TxTime before = tx.last();
  EXPECT_EQ(store->request_erasure("S1").status().code(), Code::kNotFound);
  EXPECT_EQ(tx.last(), before);
  EXPECT_EQ(store->request_erasure("nobody").status().code(), Code::kNotFound);
  EXPECT_EQ(store->erasure_status(12345).status().code(), Code::kNotFound);
  EXPECT_EQ(store->ListErasureRequests().value().size(), 1u);
}

// ------------------------------------------------------------------- T5 ----

TEST(T5, RetentionPostponesWithStoredReasonAndAuthorizesOnRetentionUntil) {
  TempDir dir("t5");
  SimClock clock(kJan1);
  TxTimeSource tx(clock);
  auto store = OpenStore(dir.sub("db"), true, clock, tx);
  ASSERT_NE(store, nullptr);
  auto rid = store->insert_record("S000001", kJan1, "9.2", kJun30, 0).value();
  ASSERT_TRUE(store->advance_clock(clock, kMar10 - kJan1).ok());
  auto id = store->request_erasure("S000001").value();
  store->WaitForErasureIdle();
  ErasureStatus st = StatusOf(*store, id);
  EXPECT_EQ(st.q.state, RequestState::kPostponed);
  ASSERT_EQ(st.q.blockers.size(), 1u);
  EXPECT_EQ(st.q.blockers[0], (values::RequestBlocker{0, rid, kJun30, 0, 0})) << "stored reason";
  EXPECT_EQ(st.q.reason_code(), 1);
  EXPECT_EQ(st.q.recheck_day, kJun30);
  EXPECT_EQ(st.q.postponed_at, id + 1);
  EXPECT_TRUE(store->read_current("S000001", rid).ok()) << "reads still succeed while postponed";
  EXPECT_TRUE(store->correct("S000001", rid, kMar1, kOpenValidEnd, "9.5").ok()) << "writes too";

  const TxTime t_postponed = tx.last();
  ASSERT_TRUE(store->advance_clock(clock, (kJun30 - 1) - kMar10).ok());
  store->WaitForErasureIdle();
  st = StatusOf(*store, id);
  EXPECT_EQ(st.q.state, RequestState::kPostponed) << "retention_until - 1: still postponed";
  EXPECT_EQ(tx.last(), t_postponed) << "an unchanged recheck writes nothing";
  EXPECT_TRUE(store->history("S000001", rid).ok());

  ASSERT_TRUE(store->advance_clock(clock, 1).ok());
  store->WaitForErasureIdle();
  st = StatusOf(*store, id);
  EXPECT_EQ(st.q.state, kRest) << st.ToString();
  EXPECT_EQ(DayOf(st.q.authorized_at), kJun30) << "authorized on exactly the retention_until day";
  EXPECT_TRUE(st.q.blockers.empty()) << "step 3 clears the reason";
  EXPECT_EQ(st.q.recheck_day, kOpenValidEnd);
  EXPECT_EQ(st.q.postponed_at, id + 1) << "kept";
  ExpectGone(*store, "S000001", rid);
}

TEST(T5, HoldOnlyPostponesUntilReleaseHold) {
  TempDir dir("t5");
  SimClock clock(kJun30);
  TxTimeSource tx(clock);
  auto store = OpenStore(dir.sub("db"), true, clock, tx);
  ASSERT_NE(store, nullptr);
  auto rid = store->insert_record("S1", kJan1, "9.2", kJun1, 0).value();  // retention expired
  auto hold = store->place_hold("S1", HoldScope::kSubject, 0).value();
  auto id = store->request_erasure("S1").value();
  store->WaitForErasureIdle();
  ErasureStatus st = StatusOf(*store, id);
  EXPECT_EQ(st.q.state, RequestState::kPostponed);
  ASSERT_EQ(st.q.blockers.size(), 1u);
  EXPECT_EQ(st.q.blockers[0], (values::RequestBlocker{1, 0, 0, hold, 0}));
  EXPECT_EQ(st.q.reason_code(), 2);
  EXPECT_EQ(st.q.recheck_day, kOpenValidEnd) << "rechecked on hold release, not on a day";
  ASSERT_TRUE(store->advance_clock(clock, 400).ok());
  store->WaitForErasureIdle();
  EXPECT_EQ(StatusOf(*store, id).q.state, RequestState::kPostponed) << "time alone does not release a hold";
  EXPECT_TRUE(store->read_current("S1", rid).ok());
  ASSERT_TRUE(store->release_hold(hold).ok());
  store->WaitForErasureIdle();
  st = StatusOf(*store, id);
  EXPECT_EQ(st.q.state, kRest) << "authorized on release_hold";
  EXPECT_GT(st.q.authorized_at, hold);
}

// Recheck triggers that ADD blockers (spec section 5): insert_record of a new record and
// set_retention re-evaluate the postponed request, and the stored reason follows.
TEST(T5, RecheckTriggersUpdateTheStoredReason) {
  TempDir dir("t5");
  SimClock clock(kMar10);
  TxTimeSource tx(clock);
  auto store = OpenStore(dir.sub("db"), true, clock, tx);
  ASSERT_NE(store, nullptr);
  auto a = store->insert_record("S1", kJan1, "a", kJun30, 0).value();
  auto id = store->request_erasure("S1").value();
  store->WaitForErasureIdle();
  const TxTime postponed_at = StatusOf(*store, id).q.postponed_at;
  auto b = store->insert_record("S1", kJan1, "b", DayFromCivil(2027, 12, 31), 0).value();
  store->WaitForErasureIdle();
  ErasureStatus st = StatusOf(*store, id);
  ASSERT_EQ(st.q.blockers.size(), 2u) << st.ToString();
  EXPECT_EQ(st.q.blockers[1].record_id, b);
  EXPECT_EQ(st.q.recheck_day, DayFromCivil(2027, 12, 31)) << "the latest retention_until";
  EXPECT_EQ(st.q.postponed_at, postponed_at) << "postponed_at = first postponement";
  EXPECT_EQ(st.q.updated_at, tx.last()) << "the reason rewrite's T is stored in updated_at";
  ASSERT_TRUE(store->set_retention("S1", b, kMar10).ok());  // b expires today
  store->WaitForErasureIdle();
  st = StatusOf(*store, id);
  ASSERT_EQ(st.q.blockers.size(), 1u);
  EXPECT_EQ(st.q.blockers[0].record_id, a);
  ASSERT_TRUE(store->set_retention("S1", a, kMar10).ok());
  store->WaitForErasureIdle();
  EXPECT_EQ(StatusOf(*store, id).q.state, kRest) << "set_retention can authorize";
}

// Spec section 5 example: RETENTION_ACTIVE until the day, then HOLD_ACTIVE; release -> at once.
TEST(T5, RetentionThenHoldMatchesTheSpecExample) {
  TempDir dir("t5");
  SimClock clock(kJan1);
  TxTimeSource tx(clock);
  auto store = OpenStore(dir.sub("db"), true, clock, tx);
  ASSERT_NE(store, nullptr);
  auto a = store->insert_record("S1", kJan1, "A", kJun30, 0).value();
  auto b = store->insert_record("S1", kJan1, "B", DayFromCivil(2027, 12, 31), 0).value();
  ASSERT_TRUE(store->advance_clock(clock, kJul1 - kJan1).ok());
  auto id = store->request_erasure("S1").value();
  store->WaitForErasureIdle();
  ErasureStatus st = StatusOf(*store, id);
  ASSERT_EQ(st.q.blockers.size(), 1u);
  EXPECT_EQ(st.q.blockers[0].record_id, b);
  EXPECT_EQ(st.q.recheck_day, DayFromCivil(2027, 12, 31));
  ASSERT_TRUE(store->advance_clock(clock, DayFromCivil(2027, 8, 1) - kJul1).ok());
  auto hold = store->place_hold("S1", HoldScope::kRecord, a).value();
  store->WaitForErasureIdle();
  ASSERT_TRUE(store->advance_clock(clock, DayFromCivil(2027, 12, 31) - DayFromCivil(2027, 8, 1)).ok());
  store->WaitForErasureIdle();
  st = StatusOf(*store, id);
  EXPECT_EQ(st.q.state, RequestState::kPostponed);
  ASSERT_EQ(st.q.blockers.size(), 1u) << st.ToString();
  EXPECT_EQ(st.q.blockers[0], (values::RequestBlocker{1, a, 0, hold, 1})) << "now HOLD_ACTIVE only";
  ASSERT_TRUE(store->release_hold(hold).ok());
  store->WaitForErasureIdle();
  EXPECT_EQ(StatusOf(*store, id).q.state, kRest);
}

// ------------------------------------------------------------------- T6 ----

TEST(T6, ThroughRequestErasureOnlyTheQEntryAppears) {
  TempDir dir("t6");
  const std::string db = dir.sub("db");
  SimClock clock(kJan1);
  {
    TxTimeSource tx(clock);
    auto store = OpenStore(db, true, clock, tx);
    ASSERT_NE(store, nullptr);
    auto cgpa = store->insert_record("S000001", kJan1, "9.2", kJun30, 0).value();
    ASSERT_TRUE(store->insert_record("S000001", kJan1, "advisory", kMar31, 1).ok());
    ASSERT_TRUE(store->correct("S000001", cgpa, kMar1, kOpenValidEnd, "9.5").ok());
    ASSERT_TRUE(store->insert_record("OTHER", kJan1, "x", kJan1, 0).ok());
    ASSERT_TRUE(store->Close().ok());
  }
  ASSERT_TRUE(clock.set_day(kJun1).ok());  // advisory expired, CGPA in retention
  const auto before = RawDump(db);
  std::int64_t id = 0;
  {
    TxTimeSource tx(clock);
    auto store = OpenStore(db, false, clock, tx);
    ASSERT_NE(store, nullptr);
    id = store->request_erasure("S000001").value();
    store->WaitForErasureIdle();
    const ErasureStatus st = StatusOf(*store, id);
    std::printf("  T6: %s\n", st.ToString().c_str());
    EXPECT_EQ(st.q.state, RequestState::kPostponed) << "the whole subject is postponed";
    ASSERT_EQ(st.q.blockers.size(), 1u);
    EXPECT_EQ(st.q.blockers[0].retention_until, kJun30);
    ASSERT_TRUE(store->Close().ok());
  }
  auto after = RawDump(db);
  const std::string qkey = keys::Encode(keys::RequestKey{id}).value();
  ASSERT_EQ(after["policy_state"].count(qkey), 1u);
  after["policy_state"].erase(qkey);
  EXPECT_EQ(after, before) << "no version, index, retention, hold or X entry may change (T6)";
}

// ------------------------------------------------------------------ T16 ----

TEST(T16, PostponedTheDayBeforeAuthorizedOnTheDay) {
  TempDir dir("t16");
  SimClock clock(kJun30 - 1);
  TxTimeSource tx(clock);
  auto store = OpenStore(dir.sub("db"), true, clock, tx);
  ASSERT_NE(store, nullptr);
  ASSERT_TRUE(store->insert_record("S1", kJan1, "a", kJun30, 0).ok());
  ASSERT_TRUE(store->insert_record("S2", kJan1, "b", kJun30, 0).ok());
  auto id1 = store->request_erasure("S1").value();
  store->WaitForErasureIdle();
  EXPECT_EQ(StatusOf(*store, id1).q.state, RequestState::kPostponed) << "retention_until - 1";
  ASSERT_TRUE(store->advance_clock(clock, 1).ok());
  store->WaitForErasureIdle();
  ErasureStatus st = StatusOf(*store, id1);
  EXPECT_EQ(st.q.state, kRest);
  EXPECT_EQ(DayOf(st.q.authorized_at), kJun30);
  // A request made on the day itself is authorized at once.
  auto id2 = store->request_erasure("S2").value();
  store->WaitForErasureIdle();
  st = StatusOf(*store, id2);
  EXPECT_EQ(st.q.state, kRest);
  EXPECT_EQ(st.q.postponed_at, kNoTxTime);
}

// The timer is woken by ordinary operations ("tests that day on every operation"): the
// clock is moved directly, without NotifyClockChanged, and a read wakes the timer.
TEST(Recheck, AnyOperationWakesTheTimerWhenARecheckDayHasCome) {
  TempDir dir("rc");
  SimClock clock(kJun30 - 1);
  TxTimeSource tx(clock);
  auto store = OpenStore(dir.sub("db"), true, clock, tx);
  ASSERT_NE(store, nullptr);
  ASSERT_TRUE(store->insert_record("S1", kJan1, "a", kJun30, 0).ok());
  auto other = store->insert_record("S2", kJan1, "b", kJan1, 0).value();
  auto id = store->request_erasure("S1").value();
  store->WaitForErasureIdle();
  ASSERT_EQ(StatusOf(*store, id).q.state, RequestState::kPostponed);
  ASSERT_TRUE(clock.set_day(kJun30).ok());
  (void)store->read_current("S2", other);  // NOT WaitForErasureIdle: the timer must do it
  bool blocked = false;
  for (int i = 0; i < 500 && !blocked; ++i) {
    blocked = StatusOf(*store, id).q.state == kRest;
    if (!blocked) std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  EXPECT_TRUE(blocked) << "the recheck timer authorized the request after an ordinary operation";
}

// Recovery puts POSTPONED requests back with one immediate recheck (ADR-11 item 4): a day
// that passed while the process was down is caught on open.
TEST(Recheck, ADayPassedWhileClosedIsCaughtOnOpen) {
  TempDir dir("rc");
  SimClock clock(kMar10);
  std::int64_t id = 0;
  std::uint64_t rid = 0;
  {
    TxTimeSource tx(clock);
    auto store = OpenStore(dir.sub("db"), true, clock, tx);
    ASSERT_NE(store, nullptr);
    rid = store->insert_record("S1", kJan1, "a", kJun30, 0).value();
    id = store->request_erasure("S1").value();
    store->WaitForErasureIdle();
    ASSERT_EQ(StatusOf(*store, id).q.state, RequestState::kPostponed);
    ASSERT_TRUE(store->Close().ok());
  }
  {
    TxTimeSource tx(clock);  // reopen before the day: still postponed with its reason
    auto store = OpenStore(dir.sub("db"), false, clock, tx);
    ASSERT_NE(store, nullptr);
    store->WaitForErasureIdle();
    const ErasureStatus st = StatusOf(*store, id);
    EXPECT_EQ(st.q.state, RequestState::kPostponed);
    EXPECT_EQ(st.q.recheck_day, kJun30);
    ASSERT_EQ(st.q.blockers.size(), 1u);
    ASSERT_TRUE(store->Close().ok());
  }
  ASSERT_TRUE(clock.set_day(kJul1).ok());
  TxTimeSource tx(clock);
  auto store = OpenStore(dir.sub("db"), false, clock, tx);
  ASSERT_NE(store, nullptr);
  store->WaitForErasureIdle();
  EXPECT_EQ(StatusOf(*store, id).q.state, kRest);
  ExpectGone(*store, "S1", rid);
}

// ---------------------------------------------------------------- cancel ----

TEST(Cancel, OnlyPostponedRequestsCanBeCancelled) {
  TempDir dir("cancel");
  const std::string db = dir.sub("db");
  SimClock clock(kMar10);
  std::int64_t cancelled = 0, second = 0;
  std::int64_t hold = 0;
  {
    TxTimeSource tx(clock);
    auto store = OpenStore(db, true, clock, tx);
    ASSERT_NE(store, nullptr);
    auto rid = store->insert_record("S1", kJan1, "a", kJan1, 0).value();
    hold = store->place_hold("S1", HoldScope::kSubject, 0).value();
    cancelled = store->request_erasure("S1").value();
    store->WaitForErasureIdle();
    ASSERT_EQ(StatusOf(*store, cancelled).q.state, RequestState::kPostponed);
    ASSERT_TRUE(store->cancel_erasure(cancelled).ok());
    ErasureStatus st = StatusOf(*store, cancelled);
    EXPECT_EQ(st.q.state, RequestState::kCancelled);
    EXPECT_EQ(st.q.cancelled_at, tx.last());
    EXPECT_EQ(store->cancel_erasure(cancelled).code(), Code::kNotCancellable) << "already cancelled";
    EXPECT_EQ(store->cancel_erasure(424242).code(), Code::kNotFound);
    // Releasing the hold does not revive the cancelled request.
    ASSERT_TRUE(store->release_hold(hold).ok());
    store->WaitForErasureIdle();
    EXPECT_EQ(StatusOf(*store, cancelled).q.state, RequestState::kCancelled);
    EXPECT_TRUE(store->read_current("S1", rid).ok());
    // Not open any more: a new request gets a new id, and goes through (eligible now).
    second = store->request_erasure("S1").value();
    EXPECT_NE(second, cancelled);
    store->WaitForErasureIdle();
    EXPECT_EQ(StatusOf(*store, second).q.state, kRest);
    EXPECT_EQ(store->cancel_erasure(second).code(), Code::kNotCancellable) << "ACCESS_BLOCKED";
    ASSERT_TRUE(store->Close().ok());
  }
  TxTimeSource tx(clock);
  auto store = OpenStore(db, false, clock, tx);
  ASSERT_NE(store, nullptr);
  store->WaitForErasureIdle();
  EXPECT_EQ(StatusOf(*store, cancelled).q.state, RequestState::kCancelled) << "survives a restart";
  EXPECT_EQ(StatusOf(*store, second).q.state, kRest);
}

TEST(Cancel, ARequestedRequestIsNotCancellable) {
  TempDir dir("cancel");
  SimClock clock(kMar10);
  TxTimeSource tx(clock);
  auto store = OpenStore(dir.sub("db"), true, clock, tx);
  ASSERT_NE(store, nullptr);
  ASSERT_TRUE(store->insert_record("S1", kJan1, "a", kJun30, 0).ok());
  // The worker is held at step 2 (it holds the subject lock there), so read the request
  // through a crash instead: a throw after step 1's write leaves it REQUESTED, unqueued.
  failpoint::ArmThrow("erasure.step1.after_write", 1);
  EXPECT_THROW((void)store->request_erasure("S1"), failpoint::FailpointThrow);
  failpoint::DisarmAll();
  auto all = store->ListErasureRequests().value();
  ASSERT_EQ(all.size(), 1u);
  EXPECT_EQ(all[0].q.state, RequestState::kRequested);
  EXPECT_EQ(store->cancel_erasure(all[0].request_id).code(), Code::kNotCancellable);
}

// ------------------------------------------------------------------ T21 ----

TEST(T21, StopAfterBlockPausesAcrossARestartAndResumeClearsIt) {
  TempDir dir("t21");
  const std::string db = dir.sub("db");
  SimClock clock(kJul1);
  std::int64_t id = 0;
  std::uint64_t rid = 0;
  {
    TxTimeSource tx(clock);
    auto store = OpenStore(db, true, clock, tx);
    ASSERT_NE(store, nullptr);
    rid = store->insert_record("S000001", kJan1, "9.2", kJun30, 0).value();
    id = store->request_erasure("S000001", StopAfter::kBlock).value();
    store->WaitForErasureIdle();
    const ErasureStatus st = StatusOf(*store, id);
    std::printf("  T21 before restart: %s\n", st.ToString().c_str());
    EXPECT_EQ(st.q.state, RequestState::kAccessBlocked);
    EXPECT_TRUE(st.q.stop_after_block);
    EXPECT_TRUE(st.paused());
    ExpectReadsErased(*store, "S000001", rid);
    EXPECT_EQ(store->correct("S000001", rid, kMar1, kOpenValidEnd, "9.5").status().code(), Code::kSubjectErasing);
    ASSERT_TRUE(store->Close().ok());
  }
  {
    TxTimeSource tx(clock);
    auto store = OpenStore(db, false, clock, tx);
    ASSERT_NE(store, nullptr);
    store->WaitForErasureIdle();
    const ErasureStatus st = StatusOf(*store, id);
    std::printf("  T21 after restart:  %s\n", st.ToString().c_str());
    EXPECT_EQ(st.q.state, RequestState::kAccessBlocked) << "state stays ACCESS_BLOCKED across the restart";
    EXPECT_TRUE(st.paused());
    ExpectReadsErased(*store, "S000001", rid);
    EXPECT_EQ(store->correct("S000001", rid, kMar1, kOpenValidEnd, "9.5").status().code(), Code::kSubjectErasing);
    EXPECT_EQ(store->insert_record("S000001", kJan1, "n", kJan1, 0).status().code(), Code::kSubjectErasing);
    EXPECT_EQ(store->request_erasure("S000001").value(), id) << "still the open request";
    // resume: one synchronous Q write clearing stop_after; a second resume writes nothing.
    const TxTime before = tx.last();
    ASSERT_TRUE(store->resume_erasure(id).ok());
    EXPECT_EQ(tx.last(), before + 1);
    EXPECT_FALSE(StatusOf(*store, id).q.stop_after_block);
    EXPECT_EQ(StatusOf(*store, id).q.updated_at, before + 1);
    ASSERT_TRUE(store->resume_erasure(id).ok());
    EXPECT_EQ(tx.last(), before + 1) << "idempotent (ADR-11 item 3)";
    EXPECT_EQ(store->resume_erasure(999).code(), Code::kNotFound);
    store->WaitForErasureIdle();
    ASSERT_TRUE(store->Close().ok());
  }
  TxTimeSource tx(clock);
  auto store = OpenStore(db, false, clock, tx);
  ASSERT_NE(store, nullptr);
  const ErasureStatus st = StatusOf(*store, id);
  EXPECT_FALSE(st.q.stop_after_block) << "the resume survives a restart";
  EXPECT_FALSE(st.paused());
  // After resume steps 4-5 ran (key removal, tombstone); the cleanup to COMPLETED is
  // Prompts 10-12. The key-file part of T21 is in tests/erasure_keys_test.cpp.
  EXPECT_EQ(st.q.state, kRest);
  ExpectGone(*store, "S000001", rid);
}

// Demo steps 4-7 on the fixed dataset (CLAUDE.md demo contract, Evaluation section 2).
TEST(Demo, StepsFourToSevenOnTheFixedDataset) {
  TempDir dir("demo");
  const std::string db = dir.sub("db");
  SimClock clock(kJan1);
  std::uint64_t cgpa = 0, note = 0;
  std::int64_t id = 0;
  {
    TxTimeSource tx(clock);
    auto store = OpenStore(db, true, clock, tx);
    ASSERT_NE(store, nullptr);
    cgpa = store->insert_record("S000001", kJan1, "9.2", kJun30, 0).value();     // step 1
    note = store->insert_record("S000001", kJan1, "advisory", kMar31, 0).value();
    ASSERT_TRUE(store->advance_clock(clock, kMar10 - kJan1).ok());                 // step 2
    ASSERT_TRUE(store->correct("S000001", cgpa, kMar1, kOpenValidEnd, "9.5").ok());
    // Step 4: Mar 15, request -> POSTPONED RETENTION_ACTIVE on CGPA, recheck_day Jun 30.
    ASSERT_TRUE(store->advance_clock(clock, kMar15 - kMar10).ok());
    id = store->request_erasure("S000001", StopAfter::kBlock).value();
    store->WaitForErasureIdle();
    ErasureStatus st = StatusOf(*store, id);
    std::printf("  step 4: %s\n", st.ToString().c_str());
    EXPECT_EQ(st.q.state, RequestState::kPostponed);
    // Spec section 5 lists EVERY blocker: on Mar 15 the advisory note (until Mar 31) is in
    // retention too. The demo text names only the CGPA record; recheck_day is the latest
    // retention_until, Jun 30, either way.
    ASSERT_EQ(st.q.blockers.size(), 2u);
    EXPECT_EQ(st.q.blockers[0], (values::RequestBlocker{0, cgpa, kJun30, 0, 0}));
    EXPECT_EQ(st.q.blockers[1], (values::RequestBlocker{0, note, kMar31, 0, 0}));
    EXPECT_EQ(st.q.recheck_day, kJun30);
    EXPECT_TRUE(store->read_valid_at("S000001", cgpa, kMar5).ok());
    // Step 5: Jun 1 SUBJECT hold, Jul 1 -> still POSTPONED, now HOLD_ACTIVE only.
    ASSERT_TRUE(store->advance_clock(clock, kJun1 - kMar15).ok());
    auto hold = store->place_hold("S000001", HoldScope::kSubject, 0).value();
    ASSERT_TRUE(store->advance_clock(clock, kJul1 - kJun1).ok());
    store->WaitForErasureIdle();
    st = StatusOf(*store, id);
    std::printf("  step 5: %s\n", st.ToString().c_str());
    EXPECT_EQ(st.q.state, RequestState::kPostponed);
    ASSERT_EQ(st.q.blockers.size(), 1u);
    EXPECT_EQ(st.q.blockers[0].kind, 1) << "HOLD_ACTIVE";
    // Step 6: release -> AUTHORIZED then ACCESS_BLOCKED within the same instant.
    ASSERT_TRUE(store->release_hold(hold).ok());
    store->WaitForErasureIdle();
    st = StatusOf(*store, id);
    std::printf("  step 6: %s\n", st.ToString().c_str());
    EXPECT_EQ(st.q.state, RequestState::kAccessBlocked);
    EXPECT_EQ(st.q.blocked_at, st.q.authorized_at + 1) << "same lock hold, consecutive commits";
    EXPECT_EQ(DayOf(st.q.authorized_at), kJul1);
    // Step 7: queries ERASED, correction SUBJECT_ERASING, unchanged after restart.
    ExpectReadsErased(*store, "S000001", cgpa);
    EXPECT_EQ(store->correct("S000001", cgpa, kMar1, kOpenValidEnd, "9.9").status().code(), Code::kSubjectErasing);
    ASSERT_TRUE(store->Close().ok());
  }
  TxTimeSource tx(clock);
  auto store = OpenStore(db, false, clock, tx);
  ASSERT_NE(store, nullptr);
  ExpectReadsErased(*store, "S000001", cgpa);
  ExpectReadsErased(*store, "S000001", note);
  EXPECT_TRUE(StatusOf(*store, id).paused());
}

// --------------------------------------------------- restart inside each step ----

struct CrashCase {
  const char* failpoint;
  bool eligible;
  // Q state left on disk by the crash; nullopt = no Q entry at all.
  std::optional<RequestState> on_disk;
};

TEST(ErasureCrash, RestartInTheMiddleOfEachStepResumesCorrectly) {
  const CrashCase cases[] = {
      {"erasure.step1.before_write", true, std::nullopt},
      {"erasure.step1.after_write", true, RequestState::kRequested},
      {"erasure.step2.before_write", true, RequestState::kRequested},
      {"erasure.step2.after_write", true, RequestState::kAuthorized},
      {"erasure.step3.before_write", true, RequestState::kAuthorized},
      {"erasure.step3.after_write", true, RequestState::kAccessBlocked},
      {"erasure.step2.before_write", false, RequestState::kRequested},
      {"erasure.step2.after_write", false, RequestState::kPostponed},
  };
  for (const CrashCase& c : cases) {
    SCOPED_TRACE(std::string(c.failpoint) + (c.eligible ? " eligible" : " postponed"));
    TempDir dir("crash");
    const std::string db = dir.sub("db");
    SimClock clock(kMar10);
    const Day retention = c.eligible ? kJan1 : kJun30;
    std::uint64_t rid = 0;
    TxTime last_before_crash = 0;
    {
      TxTimeSource tx(clock);
      auto store = OpenStore(db, true, clock, tx);
      ASSERT_NE(store, nullptr);
      rid = store->insert_record("S1", kJan1, "9.2", retention, 0).value();
      ASSERT_TRUE(store->insert_record("S2", kJan1, "7.0", retention, 0).ok());
      failpoint::ArmThrow(c.failpoint, 1);
      if (std::string(c.failpoint).rfind("erasure.step1", 0) == 0) {
        EXPECT_THROW((void)store->request_erasure("S1"), failpoint::FailpointThrow);
      } else {
        ASSERT_TRUE(store->request_erasure("S1").ok());
        store->WaitForErasureIdle();
        EXPECT_TRUE(store->ErasureWorkerCrashed());
      }
      failpoint::DisarmAll();
      auto all = store->ListErasureRequests().value();
      if (!c.on_disk) {
        EXPECT_TRUE(all.empty());
      } else {
        ASSERT_EQ(all.size(), 1u);
        EXPECT_EQ(all[0].q.state, *c.on_disk) << all[0].ToString();
      }
      last_before_crash = tx.last();
      ASSERT_TRUE(store->Close().ok());
    }
    TxTimeSource tx(clock);
    auto store = OpenStore(db, false, clock, tx);
    ASSERT_NE(store, nullptr);
    EXPECT_GE(tx.last(), store->ScanMaxTxTime().value());
    // AUTHORIZED on disk: recovery repeats step 3 before Open returns.
    if (c.on_disk == RequestState::kAuthorized || c.on_disk == RequestState::kAccessBlocked) {
      const Code c0 = store->read_current("S1", rid).status().code();
      EXPECT_TRUE(c0 == Code::kErased || c0 == Code::kNotFound) << "before any operation: " << CodeName(c0);
    }
    store->WaitForErasureIdle();
    auto all = store->ListErasureRequests().value();
    if (!c.on_disk) {
      EXPECT_TRUE(all.empty()) << "the request never existed";
      EXPECT_TRUE(store->read_current("S1", rid).ok());
      ASSERT_TRUE(store->request_erasure("S1").ok()) << "and can be made again";
      continue;
    }
    ASSERT_EQ(all.size(), 1u);
    const ErasureStatus& st = all[0];
    if (c.eligible) {
      EXPECT_EQ(st.q.state, kRest) << st.ToString();
      EXPECT_NE(st.q.authorized_at, kNoTxTime);
      EXPECT_GT(st.q.blocked_at, st.q.authorized_at);
      ExpectGone(*store, "S1", rid);
      auto d = store->DumpAll().value();
      ASSERT_EQ(d.size(), 1u);
      EXPECT_EQ(d[0].external_id, "S2");
    } else {
      EXPECT_EQ(st.q.state, RequestState::kPostponed) << st.ToString();
      ASSERT_EQ(st.q.blockers.size(), 1u);
      EXPECT_EQ(st.q.recheck_day, kJun30);
      EXPECT_TRUE(store->read_current("S1", rid).ok());
    }
    EXPECT_GE(tx.last(), last_before_crash) << "the floor covers every erasure commit";
  }
}

// An error (not a crash) in a step records last_error and the step is retried.
TEST(ErasureCrash, AnErrorInAStepIsRetried) {
  TempDir dir("err");
  SimClock clock(kMar10);
  TxTimeSource tx(clock);
  auto store = OpenStore(dir.sub("db"), true, clock, tx);
  ASSERT_NE(store, nullptr);
  auto rid = store->insert_record("S1", kJan1, "a", kJan1, 0).value();
  failpoint::ArmError("erasure.step3.before_write", Status::Error("injected I/O error"), 2);
  auto id = store->request_erasure("S1").value();
  store->WaitForErasureIdle();
  failpoint::DisarmAll();
  const ErasureStatus st = StatusOf(*store, id);
  EXPECT_EQ(st.q.state, kRest) << st.ToString();
  EXPECT_EQ(st.q.last_error, 0) << "cleared by the successful write";
  ExpectGone(*store, "S1", rid);
}

// ----------------------------------------------------------- concurrency ----

// Readers and writers on the subject race its erasure (FL_JOBS threads). Every read is the
// full record or ERASED and never data again after ERASED; a call started after the
// request reached ACCESS_BLOCKED is refused; accepted writes + 3 erasure commits = T drawn.
TEST(ErasureConcurrency, ReadsAndWritesDuringARequest) {
  TempDir dir("erc");
  SimClock clock(kMar10);
  TxTimeSource tx(clock);
  auto store = OpenStore(dir.sub("db"), true, clock, tx);
  ASSERT_NE(store, nullptr);
  const auto rid = store->insert_record("S1", kJan1, "p0", kJan1, 0).value();
  const auto rid2 = store->insert_record("S2", kJan1, "q0", kJan1, 0).value();
  const TxTime t0 = tx.last();
  const unsigned threads = testing::ConcurrencyThreads();
  const unsigned readers = std::max(1u, threads / 2), writers = std::max(1u, threads - readers);
  std::atomic<bool> go{false}, blocked_seen{false};
  std::atomic<int> ok_writes{0}, refused{0}, ok_reads{0}, erased{0}, bad{0}, other_writes{0};
  std::atomic<std::int64_t> request_id{0};
  std::vector<std::thread> pool;
  for (unsigned r = 0; r < readers; ++r) {
    pool.emplace_back([&] {
      while (!go.load()) std::this_thread::yield();
      bool seen = false;
      for (int i = 0; i < 300; ++i) {
        const bool after = blocked_seen.load();
        auto h = store->history("S1", rid);
        if (h.ok()) {
          if (seen || after || h.value().empty()) ++bad;
          ++ok_reads;
        } else if (h.status().code() == Code::kErased) {
          seen = true;
          ++erased;
        } else {
          ++bad;
        }
        if (!store->read_current("S2", rid2).ok()) ++bad;  // other subjects unaffected
      }
    });
  }
  for (unsigned w = 0; w < writers; ++w) {
    pool.emplace_back([&, w] {
      while (!go.load()) std::this_thread::yield();
      for (int i = 0; i < 120; ++i) {
        const bool after = blocked_seen.load();
        auto c = store->correct("S1", rid, kJan1 + static_cast<Day>((w * 120 + i) % 300), kOpenValidEnd, "p");
        if (c.ok()) {
          if (after) ++bad;
          ++ok_writes;
        } else if (c.status().code() == Code::kSubjectErasing) {
          ++refused;
        } else {
          ++bad;
        }
        if (i % 10 == 0) {
          if (store->correct("S2", rid2, kJan1 + i, kOpenValidEnd, "q").ok()) ++other_writes; else ++bad;
        }
      }
    });
  }
  std::thread requester([&] {
    while (!go.load()) std::this_thread::yield();
    while (ok_writes.load() < 30) std::this_thread::yield();
    // stop_after=block keeps the subject at ACCESS_BLOCKED, so this test is about step 3
    // exactly (T9 in erasure_keys_test.cpp runs on through step 5).
    auto id = store->request_erasure("S1", StopAfter::kBlock);
    EXPECT_TRUE(id.ok());
    request_id = id.value();
    store->WaitForErasureIdle();
    if (store->erasure_status(id.value()).value().q.state == RequestState::kAccessBlocked) blocked_seen = true;
  });
  go = true;
  for (auto& t : pool) t.join();
  requester.join();
  std::printf("  %u readers, %u writers: %d reads ok, %d ERASED; %d writes ok, %d SUBJECT_ERASING\n", readers,
              writers, ok_reads.load(), erased.load(), ok_writes.load(), refused.load());
  EXPECT_EQ(bad.load(), 0);
  EXPECT_TRUE(blocked_seen.load());
  EXPECT_GT(refused.load(), 0);
  EXPECT_EQ(tx.last() - t0, ok_writes.load() + other_writes.load() + 3)
      << "one T per accepted write, three for request + authorize + block";
  StoreInvariantChecker checker;
  Status inv = checker.Check(*store);
  EXPECT_TRUE(inv.ok()) << inv.ToString();
  // No version of S1 was committed after its X entry: every tx_start is below blocked_at.
  const TxTime blocked_at = StatusOf(*store, request_id.load()).q.blocked_at;
  const auto dump = store->DumpAll().value();
  for (const auto& s : dump) {
    if (s.external_id != "S1") continue;
    for (const auto& [r, vs] : s.records) {
      for (const Version& v : vs) EXPECT_LT(v.tx_start, blocked_at);
    }
  }
}

// Many postponed subjects; threads release holds, change retention, insert, request and
// cancel concurrently with clock advances. Every request ends in a state consistent
// with its subject, and the in-memory index agrees with a reopen.
TEST(ErasureConcurrency, ManyRequestsWithConcurrentTriggers) {
  TempDir dir("erc");
  const std::string db = dir.sub("db");
  SimClock clock(kMar10);
  const unsigned threads = testing::ConcurrencyThreads();
  const int subjects = 24;
  std::vector<std::string> ext;
  std::vector<std::int64_t> holds;
  std::vector<std::uint64_t> rids;
  std::vector<std::int64_t> ids(subjects);
  {
    TxTimeSource tx(clock);
    auto store = OpenStore(db, true, clock, tx);
    ASSERT_NE(store, nullptr);
    for (int i = 0; i < subjects; ++i) {
      ext.push_back("S" + std::to_string(1000 + i));
      rids.push_back(store->insert_record(ext.back(), kJan1, "x", kJun30, 0).value());
      holds.push_back(store->place_hold(ext.back(), HoldScope::kSubject, 0).value());
    }
    std::vector<std::thread> pool;
    std::atomic<int> next{0}, bad{0};
    for (unsigned t = 0; t < threads; ++t) {
      pool.emplace_back([&] {
        for (int i = next++; i < subjects; i = next++) {
          auto id = store->request_erasure(ext[i]);
          if (!id.ok()) { ++bad; continue; }
          ids[i] = id.value();
          if (i % 4 == 0) {
            store->WaitForErasureIdle();
            if (!store->cancel_erasure(id.value()).ok()) ++bad;  // POSTPONED by hold + retention
          } else if (i % 4 == 1) {
            if (!store->release_hold(holds[i]).ok()) ++bad;
          } else if (i % 4 == 2) {
            // set_retention first: once the hold is released the request may be authorized
            // at once (the clock thread can be past Jun 30), and the Freeze then refuses it.
            if (!store->set_retention(ext[i], rids[i], kMar10).ok()) ++bad;
            if (!store->release_hold(holds[i]).ok()) ++bad;  // -> eligible
          } else {
            if (!store->insert_record(ext[i], kJan1, "y", kJan1, 0).ok()) ++bad;  // hold stays
          }
        }
      });
    }
    std::thread clocker([&] {
      for (int d = 0; d < 5; ++d) {
        (void)store->advance_clock(clock, 30);
        std::this_thread::yield();
      }
    });
    for (auto& t : pool) t.join();
    clocker.join();
    EXPECT_EQ(bad.load(), 0);
    ASSERT_TRUE(store->advance_clock(clock, kJul1 - clock.day() > 0 ? kJul1 - clock.day() : 0).ok());
    store->WaitForErasureIdle();
    auto check = [&](Store& s, const char* when) {
      SCOPED_TRACE(when);
      for (int i = 0; i < subjects; ++i) {
        const ErasureStatus st = StatusOf(s, ids[i]);
        RequestState want = i % 4 == 0 ? RequestState::kCancelled
                          : i % 4 == 3 ? RequestState::kPostponed
                                       : kRest;
        EXPECT_EQ(st.q.state, want) << ext[i] << ": " << st.ToString();
      }
    };
    check(*store, "live");
    ASSERT_TRUE(store->Close().ok());
    TxTimeSource tx2(clock);
    auto again = OpenStore(db, false, clock, tx2);
    ASSERT_NE(again, nullptr);
    again->WaitForErasureIdle();
    check(*again, "after restart");
  }
}

}  // namespace
}  // namespace forgetlsm
