// LockManager (spec section 9, ADR-8): stripe selection and the run-time lock-order check.
#include "engine/lock_manager.h"

#include <gtest/gtest.h>

#include <set>
#include <string>

namespace forgetlsm {
namespace {

keys::Token TokenWithFirstByte(std::uint8_t b) {
  keys::Token t{};
  t[0] = b;
  return t;
}

TEST(LockManager, StripesAreInRangeAndDeterministic) {
  std::set<std::size_t> seen;
  for (int i = 0; i < 4096; ++i) {
    const std::string ext = "S" + std::to_string(i);
    const std::size_t e = LockManager::ExternalStripe(ext);
    EXPECT_LT(e, LockManager::kStripes);
    EXPECT_EQ(e, LockManager::ExternalStripe(ext));
    seen.insert(e);
  }
  EXPECT_GT(seen.size(), 900u);  // spread over the 1,024 stripes
  EXPECT_NE(LockManager::SubjectStripe(TokenWithFirstByte(1)),
            LockManager::SubjectStripe(TokenWithFirstByte(2)));
  EXPECT_LT(LockManager::SubjectStripe(TokenWithFirstByte(255)), LockManager::kStripes);
}

TEST(LockManager, AllowedOrderAndSkippingWork) {
  LockManager lm;
  const keys::Token t = TokenWithFirstByte(7);
  {
    LockManager::ExternalGuard e(lm, "S1");
    LockManager::SubjectGuard s(lm, t, LockManager::Mode::kExclusive);
    LockManager::CommitGuard c(lm);
  }
  {
    LockManager::SubjectGuard s(lm, t, LockManager::Mode::kShared);
  }
  {
    LockManager::CommitGuard c(lm);
  }
  // Released in reverse order, so the full order can be taken again.
  LockManager::ExternalGuard e(lm, "S1");
  LockManager::SubjectGuard s(lm, t, LockManager::Mode::kExclusive);
  LockManager::CommitGuard c(lm);
}

class LockOrderDeathTest : public ::testing::Test {
 protected:
  void SetUp() override { GTEST_FLAG_SET(death_test_style, "threadsafe"); }
};

TEST_F(LockOrderDeathTest, SubjectAfterCommitAborts) {
  EXPECT_DEATH(
      {
        LockManager lm;
        LockManager::CommitGuard c(lm);
        LockManager::SubjectGuard s(lm, TokenWithFirstByte(1), LockManager::Mode::kShared);
      },
      "lock order violation");
}

TEST_F(LockOrderDeathTest, ExternalAfterSubjectAborts) {
  EXPECT_DEATH(
      {
        LockManager lm;
        LockManager::SubjectGuard s(lm, TokenWithFirstByte(1), LockManager::Mode::kExclusive);
        LockManager::ExternalGuard e(lm, "S1");
      },
      "lock order violation");
}

TEST_F(LockOrderDeathTest, SecondSubjectStripeAborts) {
  EXPECT_DEATH(
      {
        LockManager lm;
        LockManager::SubjectGuard a(lm, TokenWithFirstByte(1), LockManager::Mode::kShared);
        LockManager::SubjectGuard b(lm, TokenWithFirstByte(2), LockManager::Mode::kShared);
      },
      "lock order violation");
}

}  // namespace
}  // namespace forgetlsm
