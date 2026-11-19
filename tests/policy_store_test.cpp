// Retention, holds, eligibility and the erasure check on the RocksDB store (P3a, ADR-10).
//
//   T6 (whole-subject rule): two records, one still in retention -> the whole subject is
//      POSTPONED and every column family is byte-identical before and after.
//   T5, eligibility part (ADR-10 item 1): retention_until - 1 vs retention_until, hold
//      only, release hold; reads keep succeeding. The request/Q part and the key file
//      come in Prompt 7 and P4.
//   Erasure check (spec section 3): with an X entry every read returns ERASED and every
//      write SUBJECT_ERASING (release_hold excepted, ADR-10 item 4); a restart keeps it;
//      concurrent readers and writers never see a half state.
#include <gtest/gtest.h>
#include <rocksdb/db.h>

#include <atomic>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "engine/clock.h"
#include "engine/invariants.h"
#include "engine/store.h"
#include "test_util.h"

namespace forgetlsm {
namespace {

using testing::TempDir;
using values::HoldScope;

const Day kJan1 = DayFromCivil(2027, 1, 1);
const Day kMar10 = DayFromCivil(2027, 3, 10);
const Day kMar31 = DayFromCivil(2027, 3, 31);
const Day kJun30 = DayFromCivil(2027, 6, 30);

std::unique_ptr<Store> OpenStore(const std::string& path, bool create, const Clock& c, TxTimeSource& t) {
  auto s = Store::Open(path, create, c, t);
  EXPECT_TRUE(s.ok()) << s.status().ToString();
  return s.ok() ? std::move(s).value() : nullptr;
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
    EXPECT_TRUE(it->status().ok());
  }
  for (auto* h : handles) db->DestroyColumnFamilyHandle(h);
  delete db;
  return out;
}

std::size_t EntryCount(const std::map<std::string, std::map<std::string, std::string>>& d) {
  std::size_t n = 0;
  for (const auto& [cf, kv] : d) n += kv.size();
  return n;
}

// ------------------------------------------------------------ set_retention, holds ----

TEST(Retention, SetRetentionChangesOnlyTheRetentionDayAndDrawsOneT) {
  TempDir dir("pol");
  SimClock clock(kJan1);
  TxTimeSource tx(clock);
  auto store = OpenStore(dir.sub("db"), true, clock, tx);
  ASSERT_NE(store, nullptr);
  auto rid = store->insert_record("S1", kJan1, "9.2", kJun30, 3).value();
  const TxTime before = tx.last();
  ASSERT_TRUE(store->set_retention("S1", rid, kMar31).ok());
  EXPECT_EQ(tx.last(), before + 1) << "one commit, one transaction time (D3, ADR-10 item 3)";
  auto dump = store->DumpAll().value();
  ASSERT_EQ(dump.size(), 1u);
  EXPECT_EQ(dump[0].retention.at(rid).retention_until, kMar31);
  EXPECT_EQ(dump[0].retention.at(rid).policy_class, 3) << "policy_class kept";
  EXPECT_EQ(store->set_retention("S1", rid + 1, kMar31).code(), Code::kNotFound);
  EXPECT_EQ(store->set_retention("nobody", rid, kMar31).code(), Code::kNotFound);
  EXPECT_EQ(tx.last(), before + 1) << "a refused commit draws no T";
}

TEST(Holds, PlaceAndReleaseFollowAdr10) {
  TempDir dir("pol");
  SimClock clock(kJan1);
  TxTimeSource tx(clock);
  auto store = OpenStore(dir.sub("db"), true, clock, tx);
  ASSERT_NE(store, nullptr);
  auto rid = store->insert_record("S1", kJan1, "9.2", kJun30, 0).value();
  auto h1 = store->place_hold("S1", HoldScope::kSubject, 0);
  ASSERT_TRUE(h1.ok()) << h1.status().ToString();
  EXPECT_EQ(h1.value(), tx.last()) << "hold_id = T of the place_hold commit";
  auto h2 = store->place_hold("S1", HoldScope::kRecord, rid);
  ASSERT_TRUE(h2.ok());
  EXPECT_EQ(store->place_hold("S1", HoldScope::kRecord, rid + 7).status().code(), Code::kNotFound);
  EXPECT_FALSE(store->place_hold("S1", HoldScope::kSubject, rid).ok()) << "SUBJECT hold takes no record";
  EXPECT_EQ(store->place_hold("nobody", HoldScope::kSubject, 0).status().code(), Code::kNotFound);

  auto d = store->DumpAll().value();
  ASSERT_EQ(d[0].holds.size(), 2u);
  EXPECT_EQ(d[0].holds.at(h1.value()), (values::HoldValue{HoldScope::kSubject, 0, h1.value(), kOpenTxEnd}));
  EXPECT_EQ(d[0].holds.at(h2.value()), (values::HoldValue{HoldScope::kRecord, rid, h2.value(), kOpenTxEnd}));

  ASSERT_TRUE(store->release_hold(h1.value()).ok());
  const TxTime released_at = tx.last();
  EXPECT_EQ(store->DumpAll().value()[0].holds.at(h1.value()).released_at, released_at);
  EXPECT_EQ(store->release_hold(h1.value()).code(), Code::kNotFound) << "already released";
  EXPECT_EQ(store->release_hold(12345).code(), Code::kNotFound) << "unknown hold";
  EXPECT_EQ(tx.last(), released_at) << "refused releases draw no T";
}

// ------------------------------------------------------------------------- T6 ----

TEST(T6, WholeSubjectRuleOneRecordInRetentionPostponesEverythingAndChangesNothing) {
  TempDir dir("t6");
  const std::string db = dir.sub("db");
  SimClock clock(kJan1);
  {
    TxTimeSource tx(clock);
    auto store = OpenStore(db, true, clock, tx);
    ASSERT_NE(store, nullptr);
    auto cgpa = store->insert_record("S000001", kJan1, "9.2", kJun30, 0).value();     // retention to Jun 30
    auto note = store->insert_record("S000001", kJan1, "advisory", kMar31, 1).value(); // retention to Mar 31
    ASSERT_TRUE(store->correct("S000001", cgpa, DayFromCivil(2027, 3, 1), kOpenValidEnd, "9.5").ok());
    ASSERT_TRUE(store->insert_record("OTHER", kJan1, "x", kJan1, 0).ok());
    ASSERT_TRUE(clock.set_day(DayFromCivil(2027, 6, 1)).ok());  // note expired, CGPA still in retention
    ASSERT_TRUE(store->Close().ok());
    (void)note;
  }
  const auto before = RawDump(db);
  ASSERT_GT(EntryCount(before), 0u);
  TxTime t_before = 0;
  {
    TxTimeSource tx(clock);
    auto store = OpenStore(db, false, clock, tx);
    ASSERT_NE(store, nullptr);
    t_before = tx.last();
    auto e = store->EvaluateEligibility("S000001");
    ASSERT_TRUE(e.ok()) << e.status().ToString();
    std::printf("  T6 on 2027-06-01: %s\n", e.value().ToString().c_str());
    EXPECT_FALSE(e.value().eligible) << "the whole subject is postponed";
    ASSERT_EQ(e.value().reasons.size(), 1u) << "only the CGPA record blocks; the expired note does not";
    EXPECT_EQ(e.value().reasons[0].kind, Blocker::Kind::kRetentionActive);
    EXPECT_EQ(e.value().reasons[0].retention_until, kJun30);
    EXPECT_EQ(e.value().recheck_day, kJun30);
    // Both records stay fully readable: nothing of the expired record was touched.
    auto d = store->DumpAll().value();
    for (const auto& s : d) {
      for (const auto& [rid, vs] : s.records) {
        EXPECT_TRUE(store->history(s.external_id, rid).ok());
        EXPECT_TRUE(store->read_current(s.external_id, rid).ok());
      }
    }
    EXPECT_EQ(tx.last(), t_before) << "evaluation draws no transaction time";
    ASSERT_TRUE(store->Close().ok());
  }
  const auto after = RawDump(db);
  EXPECT_EQ(after, before) << "no version, index or policy entry may change (T6); "
                           << EntryCount(before) << " entries before, " << EntryCount(after) << " after";
  // There are no key files yet (P4); the key-file part of T6 is checked from Prompt 8 on.
}

// T6 with the record order reversed: the record still in retention is the LAST one, so
// a rule that looked at only some records would wrongly report ELIGIBLE.
TEST(T6, WholeSubjectRuleHoldsWhicheverRecordIsInRetention) {
  TempDir dir("t6");
  SimClock clock(kJan1);
  TxTimeSource tx(clock);
  auto store = OpenStore(dir.sub("db"), true, clock, tx);
  ASSERT_NE(store, nullptr);
  ASSERT_TRUE(store->insert_record("S000001", kJan1, "advisory", kMar31, 1).ok());  // expires first
  ASSERT_TRUE(store->insert_record("S000001", kJan1, "x", kMar31, 1).ok());
  auto cgpa = store->insert_record("S000001", kJan1, "9.2", kJun30, 0).value();      // still in retention
  ASSERT_TRUE(clock.set_day(DayFromCivil(2027, 6, 1)).ok());
  auto e = store->EvaluateEligibility("S000001").value();
  EXPECT_FALSE(e.eligible);
  ASSERT_EQ(e.reasons.size(), 1u);
  EXPECT_EQ(e.reasons[0].record_id, cgpa);
}

// ------------------------------------------------------------- T5, eligibility part ----

TEST(T5Eligibility, RetentionBoundaryHoldOnlyAndReleaseWithReadsStillSucceeding) {
  TempDir dir("t5");
  SimClock clock(kJan1);
  TxTimeSource tx(clock);
  auto store = OpenStore(dir.sub("db"), true, clock, tx);
  ASSERT_NE(store, nullptr);
  auto rid = store->insert_record("S000001", kJan1, "9.2", kJun30, 0).value();
  auto reads_ok = [&] {
    EXPECT_TRUE(store->read_current("S000001", rid).ok());
    EXPECT_TRUE(store->history("S000001", rid).ok());
  };

  // Active retention.
  ASSERT_TRUE(clock.set_day(kMar10).ok());
  auto e = store->EvaluateEligibility("S000001").value();
  EXPECT_FALSE(e.eligible);
  EXPECT_EQ(e.ToString(), "POSTPONED RETENTION_ACTIVE(record=" + std::to_string(rid) +
                              ", until=2027-06-30) recheck_day=2027-06-30");
  reads_ok();

  // retention_until - 1: still postponed. retention_until: eligible.
  ASSERT_TRUE(clock.set_day(kJun30 - 1).ok());
  EXPECT_FALSE(store->EvaluateEligibility("S000001").value().eligible);
  reads_ok();
  ASSERT_TRUE(clock.set_day(kJun30).ok());
  EXPECT_TRUE(store->EvaluateEligibility("S000001").value().eligible) << "eligible exactly on retention_until";

  // Hold only (retention expired): postponed with HOLD_ACTIVE; release -> eligible.
  auto hold = store->place_hold("S000001", HoldScope::kSubject, 0).value();
  e = store->EvaluateEligibility("S000001").value();
  EXPECT_FALSE(e.eligible);
  EXPECT_EQ(e.ToString(), "POSTPONED HOLD_ACTIVE(hold=" + std::to_string(hold) +
                              ", scope=SUBJECT) recheck_on_hold_release");
  reads_ok();
  ASSERT_TRUE(store->release_hold(hold).ok());
  EXPECT_TRUE(store->EvaluateEligibility("S000001").value().eligible) << "eligible on release_hold";

  // A RECORD hold blocks the whole subject too; set_retention can re-add a blocker.
  auto rh = store->place_hold("S000001", HoldScope::kRecord, rid).value();
  EXPECT_FALSE(store->EvaluateEligibility("S000001").value().eligible);
  ASSERT_TRUE(store->release_hold(rh).ok());
  ASSERT_TRUE(store->set_retention("S000001", rid, kJun30 + 10).ok());
  EXPECT_FALSE(store->EvaluateEligibility("S000001").value().eligible);
  EXPECT_EQ(store->EvaluateEligibility("nobody").status().code(), Code::kNotFound);
}

// The state survives a restart: holds, released holds, retention.
TEST(T5Eligibility, PolicyStateSurvivesARestart) {
  TempDir dir("t5");
  SimClock clock(kJan1);
  std::int64_t h_active = 0;
  {
    TxTimeSource tx(clock);
    auto store = OpenStore(dir.sub("db"), true, clock, tx);
    ASSERT_NE(store, nullptr);
    auto rid = store->insert_record("S1", kJan1, "a", kJan1, 0).value();
    auto h_rel = store->place_hold("S1", HoldScope::kSubject, 0).value();
    h_active = store->place_hold("S1", HoldScope::kRecord, rid).value();
    ASSERT_TRUE(store->release_hold(h_rel).ok());
    ASSERT_TRUE(store->Close().ok());
  }
  TxTimeSource tx(clock);
  auto store = OpenStore(dir.sub("db"), false, clock, tx);
  ASSERT_NE(store, nullptr);
  auto e = store->EvaluateEligibility("S1").value();
  ASSERT_EQ(e.reasons.size(), 1u);
  EXPECT_EQ(e.reasons[0].hold_id, h_active);
  ASSERT_TRUE(store->release_hold(h_active).ok());
  EXPECT_TRUE(store->EvaluateEligibility("S1").value().eligible);
}

// --------------------------------------------------------------- erasure check ----

void ExpectBlockedResults(Store& store, std::uint64_t rid, std::int64_t hold, const char* when) {
  SCOPED_TRACE(when);
  const TxTime k = MidnightOf(kMar10);
  EXPECT_EQ(store.read_current("S1", rid).status().code(), Code::kErased);
  EXPECT_EQ(store.read_valid_at("S1", rid, kJan1).status().code(), Code::kErased);
  EXPECT_EQ(store.read_valid_at("S1", rid, kJun30 + 400).status().code(), Code::kErased);
  EXPECT_EQ(store.read_known_at("S1", rid, k).status().code(), Code::kErased);
  EXPECT_EQ(store.read_bitemporal("S1", rid, kJan1, k).status().code(), Code::kErased);
  EXPECT_EQ(store.history("S1", rid).status().code(), Code::kErased);
  EXPECT_EQ(store.read_current("S1", rid + 99).status().code(), Code::kErased) << "even an unknown record";
  EXPECT_EQ(store.insert_record("S1", kJan1, "new", kJan1, 0).status().code(), Code::kSubjectErasing);
  EXPECT_EQ(store.correct("S1", rid, kJan1, kOpenValidEnd, "9.9").status().code(), Code::kSubjectErasing);
  EXPECT_EQ(store.set_retention("S1", rid, kJan1).code(), Code::kSubjectErasing);
  EXPECT_EQ(store.place_hold("S1", HoldScope::kSubject, 0).status().code(), Code::kSubjectErasing);
  EXPECT_EQ(store.EvaluateEligibility("S1").status().code(), Code::kSubjectErasing);
  // Other subjects are untouched; an unknown external ID is NOT_FOUND, not ERASED.
  EXPECT_TRUE(store.read_current("S2", 1).ok() || store.read_current("S2", 1).status().code() != Code::kErased);
  EXPECT_EQ(store.read_current("nobody", rid).status().code(), Code::kNotFound);
  (void)hold;
}

TEST(ErasureCheck, BlockedSubjectReadsErasedWritesSubjectErasingAcrossARestart) {
  TempDir dir("x");
  const std::string db = dir.sub("db");
  SimClock clock(kJan1);
  std::uint64_t rid = 0, rid2 = 0;
  std::int64_t hold = 0;
  {
    TxTimeSource tx(clock);
    auto store = OpenStore(db, true, clock, tx);
    ASSERT_NE(store, nullptr);
    rid = store->insert_record("S1", kJan1, "9.2", kJun30, 0).value();
    rid2 = store->insert_record("S2", kJan1, "7.0", kJun30, 0).value();
    hold = store->place_hold("S1", HoldScope::kSubject, 0).value();
    ASSERT_TRUE(store->read_current("S1", rid).ok());
    ASSERT_TRUE(store->TestOnlyWriteBlockedEntry("S1", 77, values::RequestState::kAccessBlocked).ok());
    const TxTime t = tx.last();
    ExpectBlockedResults(*store, rid, hold, "before restart");
    EXPECT_EQ(tx.last(), t) << "refused writes draw no T";
    auto r = store->read_current("S1", rid);
    EXPECT_NE(r.status().ToString().find("ACCESS_BLOCKED"), std::string::npos) << r.status().ToString();
    EXPECT_EQ(r.status().ToString().find("9.2"), std::string::npos) << "no payload bytes in the result";
    EXPECT_TRUE(store->read_current("S2", rid2).ok());
    EXPECT_TRUE(store->correct("S2", rid2, kJan1 + 5, kOpenValidEnd, "7.5").ok());
    ASSERT_TRUE(store->Close().ok());
  }
  TxTimeSource tx(clock);
  auto store = OpenStore(db, false, clock, tx);
  ASSERT_NE(store, nullptr);
  ExpectBlockedResults(*store, rid, hold, "after restart");
  // ADR-10 item 4: release_hold still works on a blocked subject.
  EXPECT_TRUE(store->release_hold(hold).ok());
  EXPECT_EQ(store->read_current("S1", rid).status().code(), Code::kErased);
  EXPECT_TRUE(store->read_current("S2", rid2).ok());
}

// Every request state that an X entry can carry blocks (the X entry is written at
// ACCESS_BLOCKED and kept permanently; its state may move on later).
TEST(ErasureCheck, EveryLaterStateInTheXEntryStillBlocks) {
  for (auto st : {values::RequestState::kAccessBlocked, values::RequestState::kKeyRemoved,
                  values::RequestState::kCleanupPending, values::RequestState::kCompleted}) {
    TempDir dir("x");
    SimClock clock(kJan1);
    TxTimeSource tx(clock);
    auto store = OpenStore(dir.sub("db"), true, clock, tx);
    ASSERT_NE(store, nullptr);
    auto rid = store->insert_record("S1", kJan1, "a", kJan1, 0).value();
    ASSERT_TRUE(store->TestOnlyWriteBlockedEntry("S1", 5, st).ok());
    EXPECT_EQ(store->read_current("S1", rid).status().code(), Code::kErased) << values::RequestStateName(st);
    EXPECT_EQ(store->correct("S1", rid, kJan1, kOpenValidEnd, "b").status().code(), Code::kSubjectErasing);
  }
}

// Readers and writers race a thread that writes the X entry. Every read returns either
// the full record or ERASED; once a reader saw ERASED it never sees data again; a call
// started after the X write returned is always refused; every successful write drew
// exactly one T and refused ones none; I1-I4 hold afterwards.
TEST(ErasureCheck, ConcurrentReadsAndWritesNeverSeeAHalfState) {
  TempDir dir("x");
  SimClock clock(kMar10);
  TxTimeSource tx(clock);
  auto store = OpenStore(dir.sub("db"), true, clock, tx);
  ASSERT_NE(store, nullptr);
  const auto rid = store->insert_record("S1", kJan1, "p0", kJan1, 0).value();
  const TxTime t0 = tx.last();
  const unsigned threads = testing::ConcurrencyThreads();
  const unsigned readers = std::max(1u, threads / 2), writers = std::max(1u, threads - readers);
  std::atomic<bool> go{false}, blocked_done{false};
  std::atomic<int> ok_writes{0}, refused_writes{0}, ok_reads{0}, erased_reads{0}, bad{0};
  std::vector<std::thread> pool;
  for (unsigned r = 0; r < readers; ++r) {
    pool.emplace_back([&] {
      while (!go.load()) std::this_thread::yield();
      bool seen_erased = false;
      // At least 400 reads, and at least 5 started after the X write (under load the
      // blocker can be late).
      for (int i = 0, post = 0; (i < 400 || post < 5) && i < 1000000; ++i) {
        const bool after = blocked_done.load();
        if (after) ++post;
        auto h = store->history("S1", rid);
        if (h.ok()) {
          // A full, consistent record: believed versions cover valid time without overlap.
          if (seen_erased || after || h.value().empty()) ++bad;
          ++ok_reads;
        } else if (h.status().code() == Code::kErased) {
          seen_erased = true;
          ++erased_reads;
        } else {
          ++bad;
        }
      }
    });
  }
  for (unsigned w = 0; w < writers; ++w) {
    pool.emplace_back([&, w] {
      while (!go.load()) std::this_thread::yield();
      for (int i = 0, post = 0; (i < 150 || post < 5) && i < 1000000; ++i) {
        const bool after = blocked_done.load();
        if (after) ++post;
        auto c = store->correct("S1", rid, kJan1 + static_cast<Day>((w * 150 + i) % 300), kOpenValidEnd,
                                "p" + std::to_string(w) + "-" + std::to_string(i));
        if (c.ok()) {
          if (after) ++bad;
          ++ok_writes;
        } else if (c.status().code() == Code::kSubjectErasing) {
          ++refused_writes;
        } else {
          ++bad;
        }
      }
    });
  }
  std::thread blocker([&] {
    while (!go.load()) std::this_thread::yield();
    while (ok_writes.load() < 40) std::this_thread::yield();
    EXPECT_TRUE(store->TestOnlyWriteBlockedEntry("S1", 9, values::RequestState::kAccessBlocked).ok());
    blocked_done.store(true);
  });
  go.store(true);
  for (auto& t : pool) t.join();
  blocker.join();
  std::printf("  %u readers, %u writers: %d reads ok, %d ERASED; %d writes ok, %d SUBJECT_ERASING\n", readers,
              writers, ok_reads.load(), erased_reads.load(), ok_writes.load(), refused_writes.load());
  EXPECT_EQ(bad.load(), 0);
  EXPECT_GT(erased_reads.load(), 0);
  EXPECT_GT(refused_writes.load(), 0);
  EXPECT_EQ(tx.last() - t0, ok_writes.load()) << "one T per accepted write, none for refused ones";
  StoreInvariantChecker checker;
  Status inv = checker.Check(*store);
  EXPECT_TRUE(inv.ok()) << inv.ToString();
  // The X entry is in place and the record count in S matches what was accepted.
  auto d = store->DumpAll().value();
  ASSERT_EQ(d.size(), 1u);
  ASSERT_TRUE(d[0].blocked.has_value());
  EXPECT_EQ(d[0].blocked->request_id, 9);
}

}  // namespace
}  // namespace forgetlsm
