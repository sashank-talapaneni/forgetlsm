// Statistics export (P6b, Prompt 13; Evaluation sections 4-5; ADR-18).
#include <gtest/gtest.h>

#include <string>

#include "engine/json.h"
#include "engine/store.h"
#include "test_util.h"

namespace forgetlsm {
namespace {

using testing::TempDir;
using values::RequestState;

const Day kJan1 = DayFromCivil(2027, 1, 1);
const Day kJul1 = DayFromCivil(2027, 7, 1);

std::uint64_t U(const json::Value& v) { return std::stoull(v.number_lexeme()); }

TEST(Stats, StatisticsJsonAndMilestones) {
  TempDir dir("st");
  SimClock clock(kJul1);
  TxTimeSource tx(clock);
  StoreOptions o;
  o.encrypt = true;
  o.keys_dir = dir.sub("keys");
  o.cleanup = CleanupMode::kPrioritized;
  o.log_dir = dir.sub("log");
  o.real_time_us = [] { return std::int64_t{1'800'000'000'000'000}; };
  auto opened = Store::Open(dir.sub("db"), true, clock, tx, nullptr, o);
  ASSERT_TRUE(opened.ok()) << opened.status().ToString();
  Store& s = *opened.value();
  EXPECT_EQ(s.logical_bytes_written(), 0u);
  const std::string p1(100, 'a'), p2(57, 'b');
  const auto r = s.insert_record("SUBJECT-STATS-0001", kJan1, p1, kJan1, 0).value();
  ASSERT_TRUE(s.correct("SUBJECT-STATS-0001", r, kJan1 + 10, kOpenValidEnd, p2).ok());
  EXPECT_FALSE(s.correct("SUBJECT-STATS-0001", 999, kJan1 + 10, kOpenValidEnd, p2).ok());
  EXPECT_EQ(s.logical_bytes_written(), 2 * keys::kVersionKeySize + 100 + 57) << "failed calls do not count";
  auto id = s.request_erasure("SUBJECT-STATS-0001").value();
  s.WaitForErasureIdle();
  ASSERT_EQ(s.erasure_status(id).value().q.state, RequestState::kCompleted);

  const auto m = s.erasure_milestones(id);
  const RequestState order[] = {RequestState::kRequested, RequestState::kAuthorized, RequestState::kAccessBlocked,
                                RequestState::kKeyRemoved, RequestState::kCleanupPending, RequestState::kCompleted};
  std::int64_t prev = 0;
  for (RequestState st : order) {
    ASSERT_EQ(m.count(st), 1u) << values::RequestStateName(st);
    EXPECT_GE(m.at(st), prev) << values::RequestStateName(st);
    prev = m.at(st);
  }
  EXPECT_TRUE(s.erasure_milestones(12345).empty());

  auto parsed = json::Parse(s.StatisticsJson());
  ASSERT_TRUE(parsed.ok()) << parsed.status().ToString();
  const auto& root = parsed.value().as_object();
  for (const char* k : {"rocksdb_tickers", "column_families", "files_by_type", "cleanup", "logical_bytes_written",
                        "audit_append_errors", "deepest_level_with_files"}) {
    EXPECT_EQ(root.count(k), 1u) << k;
  }
  const auto& t = root.at("rocksdb_tickers").as_object();
  EXPECT_GT(U(t.at("rocksdb.bytes.written")), 0u);
  EXPECT_GT(U(t.at("rocksdb.wal.bytes")), 0u);
  EXPECT_GT(U(t.at("rocksdb.flush.write.bytes")), 0u) << "cleanup flushed";
  EXPECT_EQ(U(root.at("logical_bytes_written")), s.logical_bytes_written());
  EXPECT_EQ(U(root.at("cleanup").as_object().at("checks_passed")), 1u);
  EXPECT_EQ(U(root.at("audit_append_errors")), 0u);
  const auto& cfs = root.at("column_families").as_object();
  for (const char* cf : {"versions", "subject_index", "policy_state", "audit_meta"}) {
    ASSERT_EQ(cfs.count(cf), 1u) << cf;
    EXPECT_EQ(cfs.at(cf).as_object().at("files_per_level").as_array().size(), 7u);
  }
  const auto& files = root.at("files_by_type").as_object();
  EXPECT_GE(U(files.at("sst").as_object().at("count")), 1u);
  EXPECT_GE(U(files.at("wal").as_object().at("count")), 1u);
  EXPECT_GE(U(files.at("manifest").as_object().at("count")), 1u);
}

}  // namespace
}  // namespace forgetlsm
