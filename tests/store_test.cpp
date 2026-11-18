// The RocksDB store: T2, correction shapes and error cases (each compared with the
// reference model), reopen, S counts vs V entries, every key and value decodes.
#include "engine/store.h"

#include <gtest/gtest.h>
#include <rocksdb/db.h>

#include <cstdio>
#include <iostream>
#include <memory>
#include <string>
#include <tuple>
#include <vector>

#include "engine/clock.h"
#include "engine/invariants.h"
#include "engine/keys.h"
#include "engine/model.h"
#include "engine/value_codec.h"
#include "test_util.h"

namespace forgetlsm {
namespace {

using forgetlsm::testing::TempDir;

const Day kJan1 = DayFromCivil(2027, 1, 1);
const Day kMar1 = DayFromCivil(2027, 3, 1);
const Day kMar5 = DayFromCivil(2027, 3, 5);
const Day kMar6 = DayFromCivil(2027, 3, 6);
const Day kMar10 = DayFromCivil(2027, 3, 10);
const Day kMar11 = DayFromCivil(2027, 3, 11);
const Day kJun30 = DayFromCivil(2027, 6, 30);

std::string FormatTx(TxTime t) {
  if (t == kOpenTxEnd) return "open";
  if (t % kMicrosPerDay == 0) return FormatDay(DayOf(t));
  return std::to_string(t);
}

std::string Table(const std::vector<Version>& versions) {
  std::string out = "  grade | valid interval             | transaction interval       | version_id\n";
  for (const Version& v : versions) {
    char line[256];
    std::snprintf(line, sizeof line, "  %-5s | %-10s to %-12s | %-10s to %-12s | %llu (tx<<8|%llu)\n",
                  v.payload.c_str(), FormatDay(v.valid_start).c_str(), FormatDay(v.valid_end).c_str(),
                  FormatTx(v.tx_start).c_str(), FormatTx(v.tx_end).c_str(),
                  static_cast<unsigned long long>(v.version_id),
                  static_cast<unsigned long long>(v.version_id & 0xFF));
    out += line;
  }
  return out;
}

Version V(std::uint64_t rid, const std::string& payload, Day vs, Day ve, TxTime ts, TxTime te, int ord) {
  Version v;
  v.record_id = rid;
  v.version_id = MakeVersionId(ts, ord);
  v.valid_start = vs;
  v.valid_end = ve;
  v.tx_start = ts;
  v.tx_end = te;
  v.payload = payload;
  return v;
}

// A store and a reference model, each with its own clock and tx source, driven in step.
class StoreTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_TRUE(dir.ok());
    OpenStore(true);
  }
  void OpenStore(bool create, StoreOptions options = {}) {
    auto s = Store::Open(dir.sub("db"), create, clock, tx, nullptr, options);
    ASSERT_TRUE(s.ok()) << s.status().ToString();
    store = std::move(s).value();
  }
  void Reopen() {
    ASSERT_TRUE(store->Close().ok());
    store.reset();
    OpenStore(false);
  }
  void AdvanceBoth(int days) {
    ASSERT_TRUE(clock.advance_days(days).ok());
    ASSERT_TRUE(mclock.advance_days(days).ok());
  }
  // Insert / correct on both; results must agree.
  std::uint64_t InsertBoth(const std::string& ext, Day from, const std::string& p) {
    auto a = store->insert_record(ext, from, p, kJun30, 0);
    auto b = model.insert_record(ext, from, p, kJun30, 0);
    EXPECT_EQ(a.status(), b.status());
    if (!a.ok() || !b.ok()) return 0;
    EXPECT_EQ(a.value(), b.value());
    return a.value();
  }
  Status CorrectBoth(const std::string& ext, std::uint64_t rid, Day a, Day e, const std::string& p,
                     std::vector<std::uint64_t>* ids = nullptr) {
    auto x = store->correct(ext, rid, a, e, p);
    auto y = model.correct(ext, rid, a, e, p);
    EXPECT_EQ(x.status(), y.status());
    if (x.ok() && y.ok()) {
      EXPECT_EQ(x.value(), y.value());
      if (ids != nullptr) *ids = x.value();
    }
    return x.status();
  }
  std::vector<Version> StoreHistory(const std::string& ext, std::uint64_t rid) {
    auto h = store->history(ext, rid);
    EXPECT_TRUE(h.ok()) << h.status().ToString();
    return h.ok() ? h.value() : std::vector<Version>{};
  }
  void ExpectSameHistory(const std::string& ext, std::uint64_t rid) {
    auto m = model.history(ext, rid);
    ASSERT_TRUE(m.ok());
    EXPECT_EQ(StoreHistory(ext, rid), m.value()) << "store:\n"
                                                 << Table(StoreHistory(ext, rid)) << "model:\n"
                                                 << Table(m.value());
  }

  TempDir dir{"store"};
  SimClock clock{kJan1};
  TxTimeSource tx{clock};
  std::unique_ptr<Store> store;
  SimClock mclock{kJan1};
  TxTimeSource mtx{mclock};
  ReferenceModel model{mclock, mtx};
};

// ---------------------------------------------------------------- T2 ----

TEST_F(StoreTest, T2WorkedExampleReadBackFromRocksDb) {
  auto rid = store->insert_record("S000001", kJan1, "9.2", kJun30, 0);
  ASSERT_TRUE(rid.ok()) << rid.status().ToString();
  const TxTime t_insert = MidnightOf(kJan1);
  EXPECT_EQ(rid.value(), MakeVersionId(t_insert, 0));
  ASSERT_TRUE(clock.set_day(kMar10).ok());
  auto ids = store->correct("S000001", rid.value(), kMar1, kOpenValidEnd, "9.5");
  ASSERT_TRUE(ids.ok()) << ids.status().ToString();
  const TxTime t_corr = MidnightOf(kMar10);
  EXPECT_EQ(ids.value(), (std::vector<std::uint64_t>{MakeVersionId(t_corr, 0), MakeVersionId(t_corr, 1)}));

  Reopen();  // read the table back from disk, not from the memtable of this handle
  const std::uint64_t r = rid.value();
  std::vector<Version> expected = {
      V(r, "9.2", kJan1, kOpenValidEnd, t_insert, t_corr, 0),
      V(r, "9.2", kJan1, kMar1, t_corr, kOpenTxEnd, 0),
      V(r, "9.5", kMar1, kOpenValidEnd, t_corr, kOpenTxEnd, 1),
  };
  auto table = StoreHistory("S000001", r);
  std::cout << "T2 version table read back from RocksDB (record " << r << "):\n" << Table(table);
  EXPECT_EQ(table, expected) << Table(table);

  auto q1 = store->read_bitemporal("S000001", r, kMar5, MidnightOf(kMar6));
  auto q2 = store->read_bitemporal("S000001", r, kMar5, MidnightOf(kMar11));
  ASSERT_TRUE(q1.ok() && q2.ok());
  ASSERT_EQ(q1.value().size(), 1u);
  ASSERT_EQ(q2.value().size(), 1u);
  EXPECT_EQ(q1.value()[0], expected[0]);
  EXPECT_EQ(q2.value()[0], expected[2]);
  std::cout << "  (v=2027-03-05, k=2027-03-06) -> " << q1.value()[0].payload
            << "\n  (v=2027-03-05, k=2027-03-11) -> " << q2.value()[0].payload << "\n";

  auto dump = store->DumpAll();
  ASSERT_TRUE(dump.ok());
  ASSERT_EQ(dump.value().size(), 1u);
  EXPECT_EQ(dump.value()[0].s.version_count, 3u);
  EXPECT_EQ(dump.value()[0].s.record_count, 1u);
  EXPECT_EQ(dump.value()[0].s.created_tx, t_insert);
  EXPECT_EQ(dump.value()[0].v_keys.size(), 3u);
}

TEST_F(StoreTest, ReadModesAtWorkedExampleBoundaries) {
  const std::uint64_t r = store->insert_record("S1", kJan1, "9.2", kJun30, 0).value();
  ASSERT_TRUE(clock.set_day(kMar10).ok());
  ASSERT_TRUE(store->correct("S1", r, kMar1, kOpenValidEnd, "9.5").ok());
  const TxTime t0 = MidnightOf(kJan1), t1 = MidnightOf(kMar10);
  auto valid = [&](Day v) -> std::string {
    auto res = store->read_valid_at("S1", r, v);
    return res.ok() ? res.value().payload : CodeName(res.status().code());
  };
  EXPECT_EQ(valid(kJan1 - 1), "NOT_FOUND");
  EXPECT_EQ(valid(kJan1), "9.2");
  EXPECT_EQ(valid(kMar1 - 1), "9.2");
  EXPECT_EQ(valid(kMar1), "9.5");
  EXPECT_EQ(valid(kOpenValidEnd - 1), "9.5");
  EXPECT_EQ(valid(kOpenValidEnd), "NOT_FOUND");
  auto known = [&](TxTime k) {
    std::vector<std::string> out;
    auto res = store->read_known_at("S1", r, k);
    EXPECT_TRUE(res.ok());
    for (const auto& v : res.value()) out.push_back(v.payload);
    return out;
  };
  using P = std::vector<std::string>;
  EXPECT_EQ(known(t0 - 1), P{});
  EXPECT_EQ(known(t0), P{"9.2"});
  EXPECT_EQ(known(t1 - 1), P{"9.2"});
  EXPECT_EQ(known(t1), (P{"9.2", "9.5"}));
  EXPECT_EQ(known(kOpenTxEnd), P{});
  ASSERT_TRUE(clock.set_day(kMar1 - 1).ok());
  EXPECT_EQ(store->read_current("S1", r).value().payload, "9.2");
  ASSERT_TRUE(clock.set_day(kMar1).ok());
  EXPECT_EQ(store->read_current("S1", r).value().payload, "9.5");
}

// ------------------------------------------------------ correction shapes ----
// Same setup as the model's ShapeTest: A [10, open); then B over [20, 30).
struct Shape {
  const char* name;
  int a;
  int e;  // -1 = open end
  const char* payload;
  std::size_t new_versions;
};

class StoreShapeTest : public StoreTest, public ::testing::WithParamInterface<Shape> {};

TEST_P(StoreShapeTest, MatchesModel) {
  const Shape& s = GetParam();
  const std::uint64_t rid = InsertBoth("S1", kJan1 + 10, "A");
  AdvanceBoth(1);
  ASSERT_TRUE(CorrectBoth("S1", rid, kJan1 + 20, kJan1 + 30, "B").ok());
  AdvanceBoth(1);
  std::vector<std::uint64_t> ids;
  ASSERT_TRUE(CorrectBoth("S1", rid, kJan1 + s.a, s.e < 0 ? kOpenValidEnd : kJan1 + s.e, s.payload, &ids).ok());
  EXPECT_EQ(ids.size(), s.new_versions);
  ExpectSameHistory("S1", rid);
  Reopen();
  ExpectSameHistory("S1", rid);
  auto dump = store->DumpAll();
  ASSERT_TRUE(dump.ok());
  EXPECT_EQ(dump.value()[0].s.version_count, model.state().subjects.at("S1").version_count);
  EXPECT_EQ(dump.value()[0].s.version_count, dump.value()[0].v_keys.size());
}

INSTANTIATE_TEST_SUITE_P(
    Shapes, StoreShapeTest,
    ::testing::Values(Shape{"inside_one_interval", 12, 15, "C", 3}, Shape{"left_edge", 20, 25, "C", 2},
                      Shape{"right_edge", 25, 30, "C", 2}, Shape{"exactly_equal", 20, 30, "C", 1},
                      Shape{"spanning_several", 15, 35, "C", 3}, Shape{"adjacent", 5, 10, "C", 1},
                      Shape{"to_open_end", 25, -1, "C", 2}, Shape{"identical_payload", 20, 30, "B", 1},
                      Shape{"touching_nothing", 0, 3, "C", 1},
                      Shape{"inside_closed_region", 40, 50, "C", 3}),
    [](const ::testing::TestParamInfo<Shape>& info) { return std::string(info.param.name); });

// ------------------------------------------------------------ errors ----

class StoreErrorTest : public StoreTest {
 protected:
  void SetUp() override {
    StoreTest::SetUp();
    r1 = InsertBoth("S1", kJan1, "x");
    r2 = InsertBoth("S2", kJan1, "y");
    before = DumpText();
    tx_before = tx.last();
    AdvanceBoth(1);
  }
  std::string DumpText() {
    auto d = store->DumpAll();
    EXPECT_TRUE(d.ok());
    std::string out;
    for (const auto& s : d.value()) {
      out += s.external_id + " " + keys::TokenHex(s.token) + " " + std::to_string(s.s.record_count) +
             " " + std::to_string(s.s.version_count) + " v=" + std::to_string(s.v_keys.size()) + "\n";
      for (const auto& [rid, vs] : s.records)
        for (const auto& v : vs) out += " " + FormatVersion(v) + "\n";
    }
    return out;
  }
  void ExpectUnchanged() {
    EXPECT_EQ(DumpText(), before);
    EXPECT_EQ(tx.last(), tx_before) << "a failed operation must not draw a transaction time";
  }
  std::uint64_t r1 = 0, r2 = 0;
  std::string before;
  TxTime tx_before = 0;
};

TEST_F(StoreErrorTest, UnknownSubject) {
  EXPECT_EQ(CorrectBoth("NOPE", r1, kJan1, kMar1, "z").code(), Code::kNotFound);
  EXPECT_EQ(store->read_current("NOPE", r1).status(), model.read_current("NOPE", r1).status());
  EXPECT_EQ(store->read_valid_at("NOPE", r1, kJan1).status().code(), Code::kNotFound);
  EXPECT_EQ(store->read_known_at("NOPE", r1, 0).status().code(), Code::kNotFound);
  EXPECT_EQ(store->read_bitemporal("NOPE", r1, kJan1, 0).status().code(), Code::kNotFound);
  EXPECT_EQ(store->history("NOPE", r1).status(), model.history("NOPE", r1).status());
  ExpectUnchanged();
}

TEST_F(StoreErrorTest, UnknownRecord) {
  EXPECT_EQ(CorrectBoth("S1", 12345, kJan1, kMar1, "z").code(), Code::kNotFound);
  EXPECT_EQ(store->history("S1", 12345).status(), model.history("S1", 12345).status());
  EXPECT_EQ(store->read_valid_at("S1", 12345, kJan1).status().code(), Code::kNotFound);
  ExpectUnchanged();
}

TEST_F(StoreErrorTest, RecordOfAnotherSubject) {
  EXPECT_EQ(CorrectBoth("S1", r2, kJan1, kMar1, "z").code(), Code::kNotFound);
  EXPECT_EQ(store->history("S1", r2).status().code(), Code::kNotFound);
  EXPECT_EQ(store->read_current("S2", r1).status().code(), Code::kNotFound);
  ExpectUnchanged();
}

TEST_F(StoreErrorTest, EmptyOrReversedInterval) {
  EXPECT_EQ(CorrectBoth("S1", r1, kMar1, kMar1, "z").code(), Code::kInvalidInterval);
  EXPECT_EQ(CorrectBoth("S1", r1, kMar1, kMar1 - 1, "z").code(), Code::kInvalidInterval);
  EXPECT_EQ(CorrectBoth("S1", r1, kOpenValidEnd, kOpenValidEnd, "z").code(), Code::kInvalidInterval);
  ExpectUnchanged();
}

TEST_F(StoreErrorTest, InsertWithEmptyIntervalOrBadExternalId) {
  EXPECT_EQ(store->insert_record("S3", kOpenValidEnd, "z", kJun30, 0).status().code(), Code::kInvalidInterval);
  EXPECT_EQ(store->insert_record("S1", kOpenValidEnd, "z", kJun30, 0).status().code(), Code::kInvalidInterval);
  EXPECT_EQ(store->insert_record("", kJan1, "z", kJun30, 0).status().code(), Code::kError);
  EXPECT_EQ(store->insert_record(std::string(65, 'x'), kJan1, "z", kJun30, 0).status().code(), Code::kError);
  ExpectUnchanged();
  EXPECT_TRUE(store->insert_record(std::string(64, 'x'), kJan1, "z", kJun30, 0).ok());
}

TEST_F(StoreTest, LowerVersionLimitRejectsAndWritesNothing) {
  StoreOptions options;
  options.max_versions_per_commit = 2;
  ASSERT_TRUE(store->Close().ok());
  store.reset();
  OpenStore(false, options);
  const std::uint64_t r = store->insert_record("S1", kJan1, "a", kJun30, 0).value();
  auto before = store->history("S1", r).value();
  const TxTime tx_before = tx.last();
  ASSERT_TRUE(clock.advance_days(1).ok());
  EXPECT_EQ(store->correct("S1", r, kJan1 + 10, kJan1 + 20, "b").status().code(), Code::kTooManyVersions);
  EXPECT_EQ(store->history("S1", r).value(), before);
  EXPECT_EQ(tx.last(), tx_before);
  auto ok = store->correct("S1", r, kJan1, kJan1 + 20, "b");
  ASSERT_TRUE(ok.ok()) << ok.status().ToString();
  EXPECT_EQ(ok.value().size(), 2u);
}

// ---------------------------------------------- subjects, counts, reopen ----

TEST_F(StoreTest, SubjectCreatedOnceWithRandomTokenAndCounts) {
  const std::uint64_t a = InsertBoth("S1", kJan1, "a");
  const std::uint64_t b = InsertBoth("S1", kMar1, "b");
  const std::uint64_t c = InsertBoth("S2", kMar1, "c");
  ASSERT_TRUE(CorrectBoth("S1", a, kJan1 + 5, kJan1 + 9, "a2").ok());
  auto dump = store->DumpAll();
  ASSERT_TRUE(dump.ok());
  ASSERT_EQ(dump.value().size(), 2u);
  const auto& s1 = dump.value()[0];
  const auto& s2 = dump.value()[1];
  EXPECT_EQ(s1.external_id, "S1");
  EXPECT_EQ(s2.external_id, "S2");
  EXPECT_NE(s1.token, s2.token);
  EXPECT_NE(s1.token, keys::Token{});
  EXPECT_EQ(s1.s.external_id, "S1");
  EXPECT_EQ(s1.s.record_count, 2u);
  EXPECT_EQ(s1.s.version_count, 5u);  // a: 1 + (closed rewrite, 2 remainders, new) = 4, b: 1
  EXPECT_EQ(s1.v_keys.size(), 5u);
  EXPECT_EQ(s1.retention.size(), 2u);
  EXPECT_EQ(s1.retention.at(b).retention_until, kJun30);
  EXPECT_EQ(s2.s.version_count, 1u);
  EXPECT_EQ(s2.records.count(c), 1u);
}

TEST_F(StoreTest, ReopenKeepsEveryReadResult) {
  std::vector<std::uint64_t> rids;
  for (int i = 0; i < 5; ++i) rids.push_back(InsertBoth("S" + std::to_string(i % 2), kJan1 + i, "p" + std::to_string(i)));
  for (int i = 0; i < 20; ++i) {
    AdvanceBoth(1);
    ASSERT_TRUE(CorrectBoth("S" + std::to_string(i % 5 % 2), rids[i % 5], kJan1 + i, kJan1 + i + 3 + (i % 4),
                            "c" + std::to_string(i)).ok());
  }
  auto snapshot = [&] {
    std::string out;
    for (std::size_t i = 0; i < rids.size(); ++i) {
      const std::string ext = "S" + std::to_string(i % 2);
      auto h = store->history(ext, rids[i]);
      EXPECT_TRUE(h.ok());
      for (const auto& v : h.value()) out += FormatVersion(v) + "\n";
      for (Day d = kJan1 - 1; d < kJan1 + 30; ++d) {
        auto r = store->read_valid_at(ext, rids[i], d);
        out += r.ok() ? r.value().payload : r.status().ToString();
        out += ";";
      }
      out += "\n";
    }
    return out;
  };
  const std::string before = snapshot();
  Reopen();
  EXPECT_EQ(snapshot(), before);
  Reopen();
  EXPECT_EQ(snapshot(), before);
  for (std::size_t i = 0; i < rids.size(); ++i) ExpectSameHistory("S" + std::to_string(i % 2), rids[i]);
}

// Scan every column family and decode every key and value; nothing else may be there.
TEST_F(StoreTest, EveryKeyAndValueDecodes) {
  std::vector<std::uint64_t> rids;
  for (int i = 0; i < 6; ++i) rids.push_back(InsertBoth("S" + std::to_string(i % 3), kJan1 + i, "p"));
  for (int i = 0; i < 12; ++i) {
    AdvanceBoth(1);
    ASSERT_TRUE(CorrectBoth("S" + std::to_string(i % 6 % 3), rids[i % 6], kJan1 + i, kJan1 + i + 2, "c").ok());
  }
  Reopen();
  Db& db = store->db();
  auto scan = [&](rocksdb::ColumnFamilyHandle* cf, auto fn) {
    std::unique_ptr<rocksdb::Iterator> it(db.raw()->NewIterator(rocksdb::ReadOptions(), cf));
    std::size_t n = 0;
    for (it->SeekToFirst(); it->Valid(); it->Next(), ++n) fn(it->key().ToString(), it->value().ToString());
    EXPECT_TRUE(it->status().ok());
    return n;
  };
  std::size_t versions = scan(db.versions(), [](const std::string& k, const std::string& v) {
    EXPECT_TRUE(keys::DecodeVersionKey(k).ok()) << "bad versions key";
    EXPECT_TRUE(values::DecodeVersionValue(v).ok()) << "bad versions value";
  });
  std::size_t e = 0, s = 0, vv = 0;
  scan(db.subject_index(), [&](const std::string& k, const std::string& v) {
    ASSERT_FALSE(k.empty());
    switch (k[0]) {
      case keys::kExternalPrefix:
        ++e;
        EXPECT_TRUE(keys::DecodeExternalKey(k).ok());
        EXPECT_EQ(v.size(), keys::kTokenSize);
        break;
      case keys::kSubjectPrefix:
        ++s;
        EXPECT_TRUE(keys::DecodeSubjectKey(k).ok());
        EXPECT_TRUE(values::DecodeSubjectValue(v).ok());
        break;
      case keys::kSubjectVersionPrefix:
        ++vv;
        EXPECT_TRUE(keys::DecodeSubjectVersionKey(k).ok());
        EXPECT_TRUE(v.empty());
        break;
      default:
        ADD_FAILURE() << "unexpected subject_index key prefix " << int(k[0]);
    }
  });
  std::size_t r = 0;
  scan(db.policy_state(), [&](const std::string& k, const std::string& v) {
    ASSERT_FALSE(k.empty());
    if (k[0] == keys::kRetentionPrefix) {
      ++r;
      EXPECT_TRUE(keys::DecodeRetentionKey(k).ok());
      EXPECT_TRUE(values::DecodeRetentionValue(v).ok());
    } else {
      ADD_FAILURE() << "unexpected policy_state key prefix " << int(k[0]);
    }
  });
  EXPECT_EQ(scan(db.audit_meta(), [](const std::string&, const std::string&) {}), 0u);
  EXPECT_EQ(e, 3u);
  EXPECT_EQ(s, 3u);
  EXPECT_EQ(r, rids.size());
  EXPECT_EQ(vv, versions);
  std::uint64_t model_versions = 0;
  for (const auto& [ext, subj] : model.state().subjects) model_versions += subj.version_count;
  EXPECT_EQ(versions, model_versions);
}


// The store-side checker passes on a correct store and catches tampering on disk.
TEST_F(StoreTest, StoreInvariantCheckerCatchesTampering) {
  const std::uint64_t r = InsertBoth("S1", kJan1, "a");
  AdvanceBoth(1);
  ASSERT_TRUE(CorrectBoth("S1", r, kJan1 + 5, kJan1 + 9, "b").ok());
  StoreInvariantChecker checker;
  ASSERT_TRUE(checker.Check(*store).ok()) << checker.Check(*store).ToString();
  auto dump = store->DumpAll().value();
  const keys::Token token = dump[0].token;
  Db& db = store->db();

  // I2: rewrite the closed insert version with a different valid_end.
  auto key = keys::Encode(keys::VersionKey{token, r, r}).value();
  std::string raw;
  ASSERT_TRUE(db.raw()->Get(rocksdb::ReadOptions(), db.versions(), key, &raw).ok());
  auto value = values::DecodeVersionValue(raw).value();
  ASSERT_NE(value.tx_end, kOpenTxEnd);
  auto tampered = value;
  tampered.valid_end = kJan1 + 100;
  ASSERT_TRUE(db.raw()->Put(db.ordinary_write(), db.versions(), key, values::Encode(tampered)).ok());
  Status s = checker.Check(*store);
  EXPECT_EQ(s.message().rfind("I2:", 0), 0u) << s.ToString();
  ASSERT_TRUE(db.raw()->Put(db.ordinary_write(), db.versions(), key, raw).ok());
  EXPECT_TRUE(checker.Check(*store).ok());

  // I4: delete one V entry.
  auto vkey = keys::Encode(keys::SubjectVersionKey{token, r, r}).value();
  ASSERT_TRUE(db.raw()->Delete(db.ordinary_write(), db.subject_index(), vkey).ok());
  s = checker.Check(*store);
  EXPECT_EQ(s.message().rfind("I4:", 0), 0u) << s.ToString();
  ASSERT_TRUE(db.raw()->Put(db.ordinary_write(), db.subject_index(), vkey, "").ok());
  EXPECT_TRUE(checker.Check(*store).ok());

  // I1: an extra open version overlapping the believed ones (S count bumped so I4 holds).
  values::VersionValue extra = value;
  extra.tx_start = tx.last() + 10;
  extra.tx_end = kOpenTxEnd;
  extra.valid_start = kJan1 + 6;
  extra.valid_end = kJan1 + 7;
  const std::uint64_t vid = MakeVersionId(extra.tx_start, 0);
  ASSERT_TRUE(db.raw()->Put(db.ordinary_write(), db.versions(),
                            keys::Encode(keys::VersionKey{token, r, vid}).value(), values::Encode(extra)).ok());
  ASSERT_TRUE(db.raw()->Put(db.ordinary_write(), db.subject_index(),
                            keys::Encode(keys::SubjectVersionKey{token, r, vid}).value(), "").ok());
  auto sv = dump[0].s;
  sv.version_count += 1;
  ASSERT_TRUE(db.raw()->Put(db.ordinary_write(), db.subject_index(), keys::Encode(keys::SubjectKey{token}).value(),
                            values::Encode(sv).value()).ok());
  s = checker.Check(*store);
  EXPECT_EQ(s.message().rfind("I1:", 0), 0u) << s.ToString();
}

}  // namespace
}  // namespace forgetlsm
