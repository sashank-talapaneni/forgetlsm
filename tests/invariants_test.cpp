// The invariant checker accepts a correct model and names each violated invariant.
#include "engine/invariants.h"

#include <gtest/gtest.h>

#include <string>

#include "engine/clock.h"
#include "engine/model.h"

namespace forgetlsm {
namespace {

const Day kJan1 = DayFromCivil(2027, 1, 1);

class InvariantsTest : public ::testing::Test {
 protected:
  void SetUp() override {
    rid = model.insert_record("S1", kJan1, "A", kJan1 + 180, 0).value();
    ASSERT_TRUE(clock.advance_days(1).ok());
    ASSERT_TRUE(model.correct("S1", rid, kJan1 + 20, kJan1 + 30, "B").ok());
    ASSERT_TRUE(check_invariants(model).ok());
  }
  ReferenceModel::Record& record() { return model.mutable_state_for_test().subjects.at("S1").records.at(rid); }
  ReferenceModel::Subject& subject() { return model.mutable_state_for_test().subjects.at("S1"); }
  Version& closed_version() { return record().versions.at(rid); }  // the insert, closed by the correction
  Version& open_version() { return record().versions.rbegin()->second; }

  void ExpectViolation(const std::string& invariant) {
    Status s = check_invariants(model);
    EXPECT_FALSE(s.ok());
    EXPECT_EQ(s.message().rfind(invariant + ":", 0), 0u) << s.ToString();
  }

  SimClock clock{kJan1};
  TxTimeSource tx{clock};
  ReferenceModel model{clock, tx};
  std::uint64_t rid = 0;
};

TEST_F(InvariantsTest, EmptyModelIsOk) {
  SimClock c(kJan1);
  TxTimeSource t(c);
  ReferenceModel empty(c, t);
  EXPECT_TRUE(check_invariants(empty).ok());
}

TEST_F(InvariantsTest, I1OverlappingBelievedVersions) {
  Version extra = open_version();
  extra.version_id += 100;
  extra.valid_start = kJan1 + 25;  // overlaps B [20, 30)
  extra.valid_end = kJan1 + 26;
  record().versions.emplace(extra.version_id, extra);
  subject().version_count += 1;
  ExpectViolation("I1");
}

TEST_F(InvariantsTest, I1OverlapInsidePastTransactionTime) {
  // Two closed versions that were believed at the same k with overlapping valid time.
  Version extra = closed_version();
  extra.version_id += 7;
  extra.valid_start = kJan1 + 100;
  record().versions.emplace(extra.version_id, extra);
  model.mutable_state_for_test().closed_log.emplace(extra.version_id, extra);
  subject().version_count += 1;
  ExpectViolation("I1");
}

TEST_F(InvariantsTest, I1AdjacentIntervalsAreFine) {
  // Replace A's left remainder [0, 20) by [10, 20): adjacent to B [20, 30), no overlap.
  Version extra = open_version();
  extra.version_id += 100;
  extra.valid_start = kJan1 + 10;
  extra.valid_end = kJan1 + 20;
  for (auto it = record().versions.begin(); it != record().versions.end(); ++it) {
    if (it->second.tx_end == kOpenTxEnd && it->second.valid_end == kJan1 + 20) {
      record().versions.erase(it);
      break;
    }
  }
  record().versions.emplace(extra.version_id, extra);
  EXPECT_TRUE(check_invariants(model).ok()) << check_invariants(model).ToString();
}

TEST_F(InvariantsTest, I2ClosedVersionPayloadChanged) {
  closed_version().payload = "tampered";
  ExpectViolation("I2");
}

TEST_F(InvariantsTest, I2ClosedVersionIntervalChanged) {
  closed_version().tx_end += 1;
  ExpectViolation("I2");
}

TEST_F(InvariantsTest, I2ClosedVersionReopened) {
  closed_version().tx_end = kOpenTxEnd;  // also overlaps the remainders, but I2 is reported
  ExpectViolation("I2");
}

TEST_F(InvariantsTest, I2ClosedVersionRemoved) {
  record().versions.erase(rid);
  subject().version_count -= 1;
  ExpectViolation("I2");
}

TEST_F(InvariantsTest, I2ClosedVersionMissingFromLog) {
  model.mutable_state_for_test().closed_log.clear();
  ExpectViolation("I2");
}

TEST_F(InvariantsTest, I3EmptyTransactionInterval) {
  open_version().tx_end = open_version().tx_start;
  ExpectViolation("I3");
}

TEST_F(InvariantsTest, I4VersionCountMismatch) {
  subject().version_count += 1;
  ExpectViolation("I4");
}

}  // namespace
}  // namespace forgetlsm
