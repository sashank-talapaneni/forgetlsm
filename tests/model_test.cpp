// Reference model (spec sections 3 and 4): T2 worked example, half-open
// boundaries, correction shapes, error cases, the per-commit version limit.
#include "engine/model.h"

#include <gtest/gtest.h>

#include <cstdio>
#include <algorithm>
#include <iostream>
#include <map>
#include <string>
#include <vector>

#include "engine/clock.h"
#include "engine/invariants.h"
#include "engine/opgen.h"
#include "model_driver.h"

namespace forgetlsm {
namespace {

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

// The version table as the spec prints it: grade | valid interval | transaction interval.
std::string Table(const std::vector<Version>& versions) {
  std::string out = "  grade | valid interval             | transaction interval       | version_id\n";
  for (const Version& v : versions) {
    char line[256];
    std::snprintf(line, sizeof line, "  %-5s | %-10s to %-12s | %-10s to %-12s | %llu (tx<<8|%llu)\n",
                  v.payload.c_str(), FormatDay(v.valid_start).c_str(),
                  FormatDay(v.valid_end).c_str(), FormatTx(v.tx_start).c_str(),
                  FormatTx(v.tx_end).c_str(), static_cast<unsigned long long>(v.version_id),
                  static_cast<unsigned long long>(v.version_id & 0xFF));
    out += line;
  }
  return out;
}

// A version of record `rid`; version_id from (tx_start, ordinal).
Version V(std::uint64_t rid, const std::string& payload, Day vs, Day ve, TxTime ts, TxTime te,
          int ordinal) {
  Version v;
  v.record_id = rid;
  v.version_id = MakeVersionId(ts, ordinal);
  v.valid_start = vs;
  v.valid_end = ve;
  v.tx_start = ts;
  v.tx_end = te;
  v.payload = payload;
  return v;
}

std::vector<std::string> Payloads(const std::vector<Version>& vs) {
  std::vector<std::string> out;
  for (const auto& v : vs) out.push_back(v.payload);
  return out;
}

class ModelTest : public ::testing::Test {
 protected:
  SimClock clock{kJan1};
  TxTimeSource tx{clock};
  ReferenceModel model{clock, tx};

  std::vector<Version> History(const std::string& ext, std::uint64_t rid) {
    auto h = model.history(ext, rid);
    EXPECT_TRUE(h.ok()) << h.status().ToString();
    return h.ok() ? h.value() : std::vector<Version>{};
  }
};

// ---------------------------------------------------------------- T2 ----

TEST_F(ModelTest, T2WorkedExample) {
  auto rid = model.insert_record("S000001", kJan1, "9.2", kJun30, 0);
  ASSERT_TRUE(rid.ok()) << rid.status().ToString();
  const TxTime t_insert = MidnightOf(kJan1);
  EXPECT_EQ(rid.value(), MakeVersionId(t_insert, 0));

  ASSERT_TRUE(clock.set_day(kMar10).ok());
  auto ids = model.correct("S000001", rid.value(), kMar1, kOpenValidEnd, "9.5");
  ASSERT_TRUE(ids.ok()) << ids.status().ToString();
  const TxTime t_corr = MidnightOf(kMar10);
  EXPECT_EQ(ids.value(), (std::vector<std::uint64_t>{MakeVersionId(t_corr, 0), MakeVersionId(t_corr, 1)}));

  // The three-row table of spec section 4, in its row order (= version_id order).
  const std::uint64_t r = rid.value();
  std::vector<Version> expected = {
      V(r, "9.2", kJan1, kOpenValidEnd, t_insert, t_corr, 0),  // insert, closed in step 3a
      V(r, "9.2", kJan1, kMar1, t_corr, kOpenTxEnd, 0),        // step 3b, left remainder
      V(r, "9.5", kMar1, kOpenValidEnd, t_corr, kOpenTxEnd, 1),  // step 4
  };
  auto table = History("S000001", r);
  std::cout << "T2 version table (record " << r << "):\n" << Table(table);
  EXPECT_EQ(table, expected) << Table(table);

  auto known_mar6 = model.read_bitemporal("S000001", r, kMar5, MidnightOf(kMar6));
  ASSERT_TRUE(known_mar6.ok());
  ASSERT_EQ(known_mar6.value().size(), 1u);
  EXPECT_EQ(known_mar6.value()[0], expected[0]);
  EXPECT_EQ(known_mar6.value()[0].payload, "9.2");

  auto known_mar11 = model.read_bitemporal("S000001", r, kMar5, MidnightOf(kMar11));
  ASSERT_TRUE(known_mar11.ok());
  ASSERT_EQ(known_mar11.value().size(), 1u);
  EXPECT_EQ(known_mar11.value()[0], expected[2]);
  EXPECT_EQ(known_mar11.value()[0].payload, "9.5");
  std::cout << "  (v=2027-03-05, k=2027-03-06) -> " << known_mar6.value()[0].payload
            << "\n  (v=2027-03-05, k=2027-03-11) -> " << known_mar11.value()[0].payload << "\n";

  EXPECT_EQ(model.state().subjects.at("S000001").version_count, 3u);
}

// ----------------------------------------------------------- boundaries ----

// Every interval boundary of the worked example at start - 1, start, end - 1, end.
TEST_F(ModelTest, HalfOpenBoundariesOfWorkedExample) {
  const std::uint64_t r = model.insert_record("S000001", kJan1, "9.2", kJun30, 0).value();
  ASSERT_TRUE(clock.set_day(kMar10).ok());
  ASSERT_TRUE(model.correct("S000001", r, kMar1, kOpenValidEnd, "9.5").ok());
  const TxTime t0 = MidnightOf(kJan1), t1 = MidnightOf(kMar10);

  auto valid = [&](Day v) -> std::string {
    auto res = model.read_valid_at("S000001", r, v);
    return res.ok() ? res.value().payload : CodeName(res.status().code());
  };
  // Believed now: 9.2 [Jan 1, Mar 1), 9.5 [Mar 1, open).
  EXPECT_EQ(valid(kJan1 - 1), "NOT_FOUND");
  EXPECT_EQ(valid(kJan1), "9.2");
  EXPECT_EQ(valid(kMar1 - 1), "9.2");
  EXPECT_EQ(valid(kMar1), "9.5");
  EXPECT_EQ(valid(kOpenValidEnd - 1), "9.5");
  EXPECT_EQ(valid(kOpenValidEnd), "NOT_FOUND");  // the open end itself is excluded

  auto known = [&](TxTime k) {
    auto res = model.read_known_at("S000001", r, k);
    EXPECT_TRUE(res.ok());
    return Payloads(res.value());
  };
  using P = std::vector<std::string>;
  EXPECT_EQ(known(t0 - 1), P{});
  EXPECT_EQ(known(t0), P{"9.2"});
  EXPECT_EQ(known(t1 - 1), P{"9.2"});
  EXPECT_EQ(known(t1), (P{"9.2", "9.5"}));
  EXPECT_EQ(known(kOpenTxEnd - 1), (P{"9.2", "9.5"}));
  EXPECT_EQ(known(kOpenTxEnd), P{});

  auto bt = [&](Day v, TxTime k) {
    auto res = model.read_bitemporal("S000001", r, v, k);
    EXPECT_TRUE(res.ok());
    return Payloads(res.value());
  };
  // The closed 9.2 [Jan 1, open) x [t0, t1).
  EXPECT_EQ(bt(kMar1, t0 - 1), P{});
  EXPECT_EQ(bt(kMar1, t0), P{"9.2"});
  EXPECT_EQ(bt(kMar1, t1 - 1), P{"9.2"});
  EXPECT_EQ(bt(kMar1, t1), P{"9.5"});
  EXPECT_EQ(bt(kJan1 - 1, t1 - 1), P{});
  EXPECT_EQ(bt(kOpenValidEnd - 1, t0), P{"9.2"});
  // The left remainder 9.2 [Jan 1, Mar 1) x [t1, open).
  EXPECT_EQ(bt(kJan1 - 1, t1), P{});
  EXPECT_EQ(bt(kJan1, t1), P{"9.2"});
  EXPECT_EQ(bt(kMar1 - 1, t1), P{"9.2"});
  EXPECT_EQ(bt(kMar1 - 1, kOpenTxEnd - 1), P{"9.2"});
  EXPECT_EQ(bt(kMar1 - 1, kOpenTxEnd), P{});
}

TEST_F(ModelTest, ReadCurrentUsesClockToday) {
  const std::uint64_t r = model.insert_record("S000001", kMar1, "9.2", kJun30, 0).value();
  ASSERT_TRUE(clock.set_day(kMar1 - 1).ok());
  EXPECT_EQ(model.read_current("S000001", r).status().code(), Code::kNotFound);
  ASSERT_TRUE(clock.set_day(kMar1).ok());
  ASSERT_TRUE(model.read_current("S000001", r).ok());
  EXPECT_EQ(model.read_current("S000001", r).value().payload, "9.2");
}

// Every read mode equals a brute-force filter of history() at all boundary points
// of every version (start - 1, start, end - 1, end in both dimensions).
TEST_F(ModelTest, ReadModesEqualBruteForceAtAllBoundaries) {
  const std::uint64_t r = model.insert_record("S1", kJan1, "a", kJun30, 0).value();
  const std::vector<std::pair<int, int>> corrections = {{20, 40}, {30, 35}, {40, 60}, {10, 20},
                                                        {5, 70},  {35, 36}, {0, 1},   {60, 61}};
  for (std::size_t i = 0; i < corrections.size(); ++i) {
    ASSERT_TRUE(clock.advance_days(1).ok());
    Day a = kJan1 + corrections[i].first, e = kJan1 + corrections[i].second;
    ASSERT_TRUE(model.correct("S1", r, a, i == 4 ? kOpenValidEnd : e, "p" + std::to_string(i)).ok());
  }
  const auto all = History("S1", r);
  std::vector<Day> vs;
  std::vector<TxTime> ks;
  for (const Version& x : all) {
    for (Day d : {x.valid_start, x.valid_end}) {
      vs.push_back(d - 1);
      vs.push_back(d);
    }
    for (TxTime t : {x.tx_start, x.tx_end}) {
      ks.push_back(t - 1);
      ks.push_back(t);
    }
  }
  for (Day v : vs) {
    std::vector<Version> believed;
    for (const Version& x : all)
      if (x.tx_end == kOpenTxEnd && x.valid_start <= v && v < x.valid_end) believed.push_back(x);
    ASSERT_LE(believed.size(), 1u);
    auto got = model.read_valid_at("S1", r, v);
    if (believed.empty()) {
      EXPECT_EQ(got.status().code(), Code::kNotFound) << v;
    } else {
      ASSERT_TRUE(got.ok()) << v;
      EXPECT_EQ(got.value(), believed[0]);
    }
    for (TxTime k : ks) {
      std::vector<Version> want;
      for (const Version& x : all)
        if (Matches(x, v, k)) want.push_back(x);
      EXPECT_EQ(model.read_bitemporal("S1", r, v, k).value(), want) << v << " " << k;
    }
  }
  for (TxTime k : ks) {
    std::vector<Version> want;
    for (const Version& x : all)
      if (x.tx_start <= k && k < x.tx_end) want.push_back(x);
    EXPECT_EQ(model.read_known_at("S1", r, k).value(), want) << k;
  }
}

// ------------------------------------------------------ correction shapes ----
//
// Common setup, days are offsets from Jan 1 (D):
//   day D:   insert A valid [10, open)                          (T0)
//   day D+1: correct [20, 30) to B                              (T1)
//   believed then: A [10,20) #0, A [30,open) #1, B [20,30) #2   (all tx [T1, open))
//   day D+2: the correction under test                          (T2)
class ShapeTest : public ModelTest {
 protected:
  void SetUp() override {
    rid = model.insert_record("S1", d(10), "A", kJun30, 0).value();
    ASSERT_TRUE(clock.advance_days(1).ok());
    ASSERT_TRUE(model.correct("S1", rid, d(20), d(30), "B").ok());
    ASSERT_TRUE(clock.advance_days(1).ok());
    s0 = V(rid, "A", d(10), kOpenValidEnd, T0, T1, 0);
    s1 = V(rid, "A", d(10), d(20), T1, kOpenTxEnd, 0);
    s2 = V(rid, "A", d(30), kOpenValidEnd, T1, kOpenTxEnd, 1);
    s3 = V(rid, "B", d(20), d(30), T1, kOpenTxEnd, 2);
    ASSERT_EQ(History("S1", rid), (std::vector<Version>{s0, s1, s2, s3}));
  }
  static Day d(int offset) { return kJan1 + offset; }
  static Version Closed(Version v) {
    v.tx_end = T2;
    return v;
  }
  std::vector<std::uint64_t> Correct(Day a, Day e, const std::string& payload) {
    auto res = model.correct("S1", rid, a, e, payload);
    EXPECT_TRUE(res.ok()) << res.status().ToString();
    return res.ok() ? res.value() : std::vector<std::uint64_t>{};
  }
  std::vector<std::uint64_t> Ids(int n) {
    std::vector<std::uint64_t> out;
    for (int i = 0; i < n; ++i) out.push_back(MakeVersionId(T2, i));
    return out;
  }
  std::uint64_t Count() { return model.state().subjects.at("S1").version_count; }

  static constexpr TxTime T0 = MidnightOf(20819);
  static constexpr TxTime T1 = MidnightOf(20820);
  static constexpr TxTime T2 = MidnightOf(20821);
  std::uint64_t rid = 0;
  Version s0, s1, s2, s3;
};

TEST_F(ShapeTest, InsideOneIntervalGivesTwoRemainders) {
  EXPECT_EQ(Correct(d(12), d(15), "C"), Ids(3));
  EXPECT_EQ(History("S1", rid),
            (std::vector<Version>{s0, Closed(s1), s2, s3,
                                  V(rid, "A", d(10), d(12), T2, kOpenTxEnd, 0),
                                  V(rid, "A", d(15), d(20), T2, kOpenTxEnd, 1),
                                  V(rid, "C", d(12), d(15), T2, kOpenTxEnd, 2)}));
  EXPECT_EQ(Count(), 7u);
}

TEST_F(ShapeTest, AtLeftEdgeOfAnInterval) {
  EXPECT_EQ(Correct(d(20), d(25), "C"), Ids(2));
  EXPECT_EQ(History("S1", rid),
            (std::vector<Version>{s0, s1, s2, Closed(s3),
                                  V(rid, "B", d(25), d(30), T2, kOpenTxEnd, 0),
                                  V(rid, "C", d(20), d(25), T2, kOpenTxEnd, 1)}));
  EXPECT_EQ(Count(), 6u);
}

TEST_F(ShapeTest, AtRightEdgeOfAnInterval) {
  EXPECT_EQ(Correct(d(25), d(30), "C"), Ids(2));
  EXPECT_EQ(History("S1", rid),
            (std::vector<Version>{s0, s1, s2, Closed(s3),
                                  V(rid, "B", d(20), d(25), T2, kOpenTxEnd, 0),
                                  V(rid, "C", d(25), d(30), T2, kOpenTxEnd, 1)}));
}

TEST_F(ShapeTest, ExactlyEqualToAnInterval) {
  EXPECT_EQ(Correct(d(20), d(30), "C"), Ids(1));
  EXPECT_EQ(History("S1", rid),
            (std::vector<Version>{s0, s1, s2, Closed(s3),
                                  V(rid, "C", d(20), d(30), T2, kOpenTxEnd, 0)}));
  EXPECT_EQ(Count(), 5u);
}

TEST_F(ShapeTest, SpanningSeveralIntervals) {
  EXPECT_EQ(Correct(d(15), d(35), "C"), Ids(3));
  // Walk by valid_start: s1 [10,20) gives the left remainder, s3 nothing, s2 the right one.
  EXPECT_EQ(History("S1", rid),
            (std::vector<Version>{s0, Closed(s1), Closed(s2), Closed(s3),
                                  V(rid, "A", d(10), d(15), T2, kOpenTxEnd, 0),
                                  V(rid, "A", d(35), kOpenValidEnd, T2, kOpenTxEnd, 1),
                                  V(rid, "C", d(15), d(35), T2, kOpenTxEnd, 2)}));
}

TEST_F(ShapeTest, AdjacentButNotOverlapping) {
  // [5, 10) ends where A [10, 20) starts: no overlap, only the new version.
  EXPECT_EQ(Correct(d(5), d(10), "C"), Ids(1));
  EXPECT_EQ(History("S1", rid),
            (std::vector<Version>{s0, s1, s2, s3, V(rid, "C", d(5), d(10), T2, kOpenTxEnd, 0)}));
  EXPECT_EQ(model.read_valid_at("S1", rid, d(9)).value().payload, "C");
  EXPECT_EQ(model.read_valid_at("S1", rid, d(10)).value().payload, "A");
}

TEST_F(ShapeTest, ToAnOpenEnd) {
  EXPECT_EQ(Correct(d(25), kOpenValidEnd, "C"), Ids(2));
  // s3 [20,30) leaves a left remainder; s2 [30, open) is covered completely.
  EXPECT_EQ(History("S1", rid),
            (std::vector<Version>{s0, s1, Closed(s2), Closed(s3),
                                  V(rid, "B", d(20), d(25), T2, kOpenTxEnd, 0),
                                  V(rid, "C", d(25), kOpenValidEnd, T2, kOpenTxEnd, 1)}));
}

TEST_F(ShapeTest, IdenticalPayloadStillCreatesVersions) {
  EXPECT_EQ(Correct(d(20), d(30), "B"), Ids(1));
  EXPECT_EQ(History("S1", rid),
            (std::vector<Version>{s0, s1, s2, Closed(s3),
                                  V(rid, "B", d(20), d(30), T2, kOpenTxEnd, 0)}));
  EXPECT_EQ(Count(), 5u);
}

TEST_F(ShapeTest, TouchingNothingBelieved) {
  EXPECT_EQ(Correct(d(0), d(3), "C"), Ids(1));
  EXPECT_EQ(History("S1", rid),
            (std::vector<Version>{s0, s1, s2, s3, V(rid, "C", d(0), d(3), T2, kOpenTxEnd, 0)}));
  EXPECT_EQ(Count(), 5u);
}

TEST_F(ShapeTest, ClosedVersionsAreNotInTheBelievedSet) {
  // s0 [10, open) is closed; a correction at [40, 50) must not touch it.
  EXPECT_EQ(Correct(d(40), d(50), "C"), Ids(3));
  auto h = History("S1", rid);
  EXPECT_EQ(h[0], s0);
}

// ------------------------------------------------------------ errors ----

class ErrorTest : public ModelTest {
 protected:
  void SetUp() override {
    r1 = model.insert_record("S1", kJan1, "x", kJun30, 0).value();
    r2 = model.insert_record("S2", kJan1, "y", kJun30, 1).value();
    before = model.Dump();
    tx_before = tx.last();
    ASSERT_TRUE(clock.advance_days(1).ok());
  }
  void ExpectUnchanged() {
    EXPECT_EQ(model.Dump(), before);
    EXPECT_EQ(tx.last(), tx_before) << "a failed operation must not draw a transaction time";
  }
  std::uint64_t r1 = 0, r2 = 0;
  std::string before;
  TxTime tx_before = 0;
};

TEST_F(ErrorTest, UnknownSubject) {
  EXPECT_EQ(model.correct("NOPE", r1, kJan1, kMar1, "z").status().code(), Code::kNotFound);
  EXPECT_EQ(model.read_current("NOPE", r1).status().code(), Code::kNotFound);
  EXPECT_EQ(model.read_valid_at("NOPE", r1, kJan1).status().code(), Code::kNotFound);
  EXPECT_EQ(model.read_known_at("NOPE", r1, 0).status().code(), Code::kNotFound);
  EXPECT_EQ(model.read_bitemporal("NOPE", r1, kJan1, 0).status().code(), Code::kNotFound);
  EXPECT_EQ(model.history("NOPE", r1).status().code(), Code::kNotFound);
  ExpectUnchanged();
}

TEST_F(ErrorTest, UnknownRecord) {
  EXPECT_EQ(model.correct("S1", 12345, kJan1, kMar1, "z").status().code(), Code::kNotFound);
  EXPECT_EQ(model.history("S1", 12345).status().code(), Code::kNotFound);
  EXPECT_EQ(model.read_valid_at("S1", 12345, kJan1).status().code(), Code::kNotFound);
  ExpectUnchanged();
}

TEST_F(ErrorTest, RecordOfAnotherSubject) {
  EXPECT_EQ(model.correct("S1", r2, kJan1, kMar1, "z").status().code(), Code::kNotFound);
  EXPECT_EQ(model.history("S1", r2).status().code(), Code::kNotFound);
  EXPECT_EQ(model.read_current("S2", r1).status().code(), Code::kNotFound);
  ExpectUnchanged();
}

TEST_F(ErrorTest, EmptyOrReversedInterval) {
  EXPECT_EQ(model.correct("S1", r1, kMar1, kMar1, "z").status().code(), Code::kInvalidInterval);
  EXPECT_EQ(model.correct("S1", r1, kMar1, kMar1 - 1, "z").status().code(), Code::kInvalidInterval);
  EXPECT_EQ(model.correct("S1", r1, kOpenValidEnd, kOpenValidEnd, "z").status().code(),
            Code::kInvalidInterval);
  ExpectUnchanged();
}

TEST_F(ErrorTest, InsertWithEmptyIntervalCreatesNothing) {
  EXPECT_EQ(model.insert_record("S3", kOpenValidEnd, "z", kJun30, 0).status().code(),
            Code::kInvalidInterval);
  EXPECT_EQ(model.insert_record("S1", kOpenValidEnd, "z", kJun30, 0).status().code(),
            Code::kInvalidInterval);
  EXPECT_EQ(model.state().subjects.count("S3"), 0u);
  ExpectUnchanged();
}

TEST_F(ErrorTest, InsertWithInvalidExternalId) {
  EXPECT_EQ(model.insert_record("", kJan1, "z", kJun30, 0).status().code(), Code::kError);
  EXPECT_EQ(model.insert_record(std::string(65, 'x'), kJan1, "z", kJun30, 0).status().code(),
            Code::kError);
  ExpectUnchanged();
  EXPECT_TRUE(model.insert_record(std::string(64, 'x'), kJan1, "z", kJun30, 0).ok());
}

TEST_F(ModelTest, InsertCreatesSubjectOnceAndCountsRecords) {
  auto r1 = model.insert_record("S1", kJan1, "a", kJun30, 1);
  auto r2 = model.insert_record("S1", kMar1, "b", kJun30, 0);
  ASSERT_TRUE(r1.ok() && r2.ok());
  EXPECT_NE(r1.value(), r2.value());
  EXPECT_EQ(r2.value(), MakeVersionId(MidnightOf(kJan1) + 1, 0));  // same day: tx = previous + 1
  const auto& s = model.state().subjects.at("S1");
  EXPECT_EQ(s.created_tx, MidnightOf(kJan1));
  EXPECT_EQ(s.record_count, 2u);
  EXPECT_EQ(s.version_count, 2u);
  EXPECT_EQ(s.records.at(r1.value()).retention_until, kJun30);
  EXPECT_EQ(s.records.at(r1.value()).policy_class, 1);
}

// ---------------------------------------------------- version limit ----

TEST(ModelLimit, LowerLimitRejectsCommitAndChangesNothing) {
  SimClock clock(kJan1);
  TxTimeSource tx(clock);
  ModelOptions options;
  options.max_versions_per_commit = 2;
  ReferenceModel model(clock, tx, options);
  const std::uint64_t r = model.insert_record("S1", kJan1, "a", kJun30, 0).value();
  const std::string before = model.Dump();
  const TxTime tx_before = tx.last();
  ASSERT_TRUE(clock.advance_days(1).ok());

  // Inside [Jan 1, open): two remainders + the new version = 3 > 2.
  auto res = model.correct("S1", r, kJan1 + 10, kJan1 + 20, "b");
  EXPECT_EQ(res.status().code(), Code::kTooManyVersions);
  EXPECT_EQ(model.Dump(), before);
  EXPECT_EQ(tx.last(), tx_before);

  // At the left edge: one remainder + the new version = 2, allowed.
  auto ok = model.correct("S1", r, kJan1, kJan1 + 20, "b");
  ASSERT_TRUE(ok.ok()) << ok.status().ToString();
  EXPECT_EQ(ok.value().size(), 2u);
}

TEST(ModelLimit, OptionIsClampedToOneThrough255) {
  SimClock clock(kJan1);
  TxTimeSource tx(clock);
  ModelOptions zero;
  zero.max_versions_per_commit = 0;
  ReferenceModel m1(clock, tx, zero);
  const std::uint64_t r = m1.insert_record("S1", kJan1, "a", kJun30, 0).value();
  EXPECT_TRUE(m1.correct("S1", r, kJan1, kOpenValidEnd, "b").ok());  // needs 1: allowed
  EXPECT_EQ(m1.correct("S1", r, kJan1, kJan1 + 5, "c").status().code(), Code::kTooManyVersions);
  EXPECT_EQ(ModelOptions{}.max_versions_per_commit, 255);
}

// Many valid-time pieces do not need many versions: at the real limit 255, a
// correction over 300 pieces closes all of them but writes one version.
TEST(ModelLimit, ManyPiecesStillWriteAtMostThreeVersions) {
  SimClock clock(kJan1);
  TxTimeSource tx(clock);
  ReferenceModel model(clock, tx);
  const std::uint64_t r = model.insert_record("S1", kJan1, "a", kJun30, 0).value();
  for (int i = 0; i < 300; ++i) {
    ASSERT_TRUE(model.correct("S1", r, kJan1 + i, kJan1 + i + 1, "p" + std::to_string(i)).ok());
  }
  auto all = model.correct("S1", r, kJan1, kOpenValidEnd, "z");
  ASSERT_TRUE(all.ok());
  EXPECT_EQ(all.value().size(), 1u);
  auto inner = model.correct("S1", r, kJan1 + 100, kJan1 + 101, "q");
  ASSERT_TRUE(inner.ok());
  EXPECT_EQ(inner.value().size(), 3u);
  auto known = model.read_known_at("S1", r, tx.last());
  ASSERT_TRUE(known.ok());
  EXPECT_EQ(known.value().size(), 3u);
}


// ------------------------------------------------------------ T3 ----

// Runs one seeded sequence; returns the full history (op, outcome) as text.
std::string RunSequence(std::uint64_t seed, int ops, bool check_each, std::map<OpShape, int>* shapes,
                        std::size_t* max_new_versions) {
  SimClock clock(kJan1);
  TxTimeSource tx(clock);
  ReferenceModel model(clock, tx);
  ModelDriver driver(clock, model);
  OpGenerator gen(seed);
  std::string log;
  for (int i = 0; i < ops; ++i) {
    GenOp op = gen.next();
    OpOutcome out = driver.Apply(op);
    log += op.ToString() + " => " + out.ToString() + "\n";
    EXPECT_EQ(out.status.code(), op.expected) << "seed " << seed << ": " << op.ToString() << " => "
                                              << out.ToString();
    if (shapes != nullptr && out.status.ok()) ++(*shapes)[op.shape];
    if (max_new_versions != nullptr && op.kind == OpKind::kCorrect && out.status.ok()) {
      *max_new_versions = std::max(*max_new_versions, out.ids.size());
    }
    if (check_each) {
      Status inv = check_invariants(model);
      if (!inv.ok()) {
        ADD_FAILURE() << "seed " << seed << " after op " << op.ToString() << ": " << inv.ToString();
        break;
      }
    }
  }
  return log + model.Dump();
}

TEST(ModelRandom, T3InvariantsHoldAfterEveryOperation) {
  std::map<OpShape, int> shapes;
  std::size_t max_new_versions = 0;
  for (std::uint64_t seed = 1; seed <= 50; ++seed) {
    RunSequence(seed, 2000, /*check_each=*/true, &shapes, &max_new_versions);
    if (HasFailure()) break;
  }
  // The sequences covered every correction shape (successful ones).
  for (OpShape s : {OpShape::kRandom, OpShape::kNested, OpShape::kAdjacent, OpShape::kIdentical,
                    OpShape::kOpenEnd, OpShape::kSpanning}) {
    EXPECT_GT(shapes[s], 0) << OpShapeName(s);
  }
  // ADR-5 item 3: one correction writes at most 3 versions, and 3 does happen.
  EXPECT_EQ(max_new_versions, 3u);
  std::cout << "T3: 50 seeds x 2000 ops, invariants checked after every op; successful ops by shape:";
  for (const auto& [shape, n] : shapes) std::cout << " " << OpShapeName(shape) << "=" << n;
  std::cout << "\n";
}

TEST(ModelRandom, SameSeedGivesIdenticalHistory) {
  for (std::uint64_t seed : {1u, 17u, 42u}) {
    std::string first = RunSequence(seed, 2000, false, nullptr, nullptr);
    std::string second = RunSequence(seed, 2000, false, nullptr, nullptr);
    EXPECT_EQ(first, second) << "seed " << seed;
    EXPECT_GT(first.size(), 10000u);
  }
  EXPECT_NE(RunSequence(1, 500, false, nullptr, nullptr), RunSequence(2, 500, false, nullptr, nullptr));
}

}  // namespace
}  // namespace forgetlsm
