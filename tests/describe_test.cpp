// describe_subject and cleanup_start_paused (P7a, Prompt 14; ADR-19).
#include <gtest/gtest.h>

#include "engine/store.h"
#include "test_util.h"

namespace forgetlsm {
namespace {

using testing::TempDir;
using values::RequestState;

const Day kJan1 = DayFromCivil(2027, 1, 1);
const Day kJul1 = DayFromCivil(2027, 7, 1);

struct Env {
  explicit Env(bool start_paused) : dir("ds"), clock(kJul1), tx(clock) {
    o.encrypt = true;
    o.keys_dir = dir.sub("keys");
    o.log_dir = dir.sub("log");
    o.cleanup_start_paused = start_paused;
    o.real_time_us = [] { return std::int64_t{1'800'000'000'000'000}; };
  }
  std::unique_ptr<Store> Open() {
    auto s = Store::Open(dir.sub("db"), true, clock, tx, nullptr, o);
    EXPECT_TRUE(s.ok()) << s.status().ToString();
    return std::move(s).value();
  }
  TempDir dir;
  SimClock clock;
  TxTimeSource tx;
  StoreOptions o;
};

TEST(Describe, RecordsHoldsAndErasureCheck) {
  Env env(false);
  auto s = env.Open();
  EXPECT_EQ(s->describe_subject("S000404").status().code(), Code::kNotFound);
  const auto r1 = s->insert_record("S000001", kJan1, "a", kJan1 + 180, 0).value();
  const auto r2 = s->insert_record("S000001", kJan1, "b", kJan1 + 89, 1).value();
  const auto h = s->place_hold("S000001", values::HoldScope::kRecord, r2).value();
  ASSERT_TRUE(s->release_hold(h).ok());
  const auto h2 = s->place_hold("S000001", values::HoldScope::kSubject, 0).value();
  auto info = s->describe_subject("S000001");
  ASSERT_TRUE(info.ok()) << info.status().ToString();
  EXPECT_EQ(info.value().token, s->TokenOf("S000001").value());
  ASSERT_EQ(info.value().records.size(), 2u);
  EXPECT_EQ(info.value().records[0].record_id, r1);
  EXPECT_EQ(info.value().records[0].retention_until, kJan1 + 180);
  EXPECT_EQ(info.value().records[1].record_id, r2);
  EXPECT_EQ(info.value().records[1].policy_class, 1);
  ASSERT_EQ(info.value().holds.size(), 2u);
  EXPECT_EQ(info.value().holds[0].first, h);
  EXPECT_FALSE(info.value().holds[0].second.active());
  EXPECT_EQ(info.value().holds[0].second.record_id, r2);
  EXPECT_EQ(info.value().holds[1].first, h2);
  EXPECT_TRUE(info.value().holds[1].second.active());
  ASSERT_TRUE(s->release_hold(h2).ok());
  auto id = s->request_erasure("S000001", StopAfter::kBlock).value();
  s->WaitForErasureIdle();
  EXPECT_EQ(s->describe_subject("S000001").status().code(), Code::kErased);
  ASSERT_TRUE(s->resume_erasure(id).ok());
  s->WaitForErasureIdle();
  EXPECT_EQ(s->describe_subject("S000001").status().code(), Code::kNotFound);
}

TEST(Describe, CleanupStartPausedKeepsTheJobQueuedAcrossARestart) {
  Env env(true);
  std::int64_t id = 0;
  {
    auto s = env.Open();
    ASSERT_TRUE(s->insert_record("S000001", kJan1, "a", kJan1, 0).ok());
    id = s->request_erasure("S000001").value();
    s->WaitForErasureIdle();
    EXPECT_EQ(s->erasure_status(id).value().q.state, RequestState::kCleanupPending);
    EXPECT_EQ(s->cleanup_stats().jobs_started, 0u);
    ASSERT_TRUE(s->Close().ok());
  }
  {
    auto s = env.Open();  // recovery queues the job; still paused
    s->WaitForErasureIdle();
    EXPECT_EQ(s->erasure_status(id).value().q.state, RequestState::kCleanupPending);
    s->SetCleanupPaused(false);
    s->WaitForErasureIdle();
    EXPECT_EQ(s->erasure_status(id).value().q.state, RequestState::kCompleted);
    ASSERT_TRUE(s->Close().ok());
  }
}

}  // namespace
}  // namespace forgetlsm
