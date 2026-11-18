// The eligibility engine (engine/policy.h, spec section 5) as a pure function.
#include "engine/policy.h"

#include <gtest/gtest.h>

namespace forgetlsm {
namespace {

using values::HoldScope;
using values::HoldValue;

const Day kJun30 = DayFromCivil(2027, 6, 30);
const Day kJul1 = DayFromCivil(2027, 7, 1);
const Day kAug1 = DayFromCivil(2027, 8, 1);
const Day kDec31 = DayFromCivil(2027, 12, 31);

HoldInfo Hold(std::int64_t id, HoldScope scope, std::uint64_t rid, bool active) {
  HoldInfo h;
  h.hold_id = id;
  h.value.scope = scope;
  h.value.record_id = rid;
  h.value.placed_at = id;
  h.value.released_at = active ? kOpenTxEnd : id + 1;
  return h;
}

TEST(Eligibility, NoRecordsNoHoldsIsEligible) {
  Eligibility e = EvaluateEligibility(kJul1, {}, {});
  EXPECT_TRUE(e.eligible);
  EXPECT_TRUE(e.reasons.empty());
  EXPECT_FALSE(e.recheck_day.has_value());
  EXPECT_EQ(e.ToString(), "ELIGIBLE");
}

// Retention is active while today < retention_until (T16 boundary, on the pure function).
TEST(Eligibility, RetentionBoundaryIsTheRetentionUntilDayItself) {
  const std::vector<RecordRetention> r = {{7, kJun30}};
  Eligibility before = EvaluateEligibility(kJun30 - 1, r, {});
  EXPECT_FALSE(before.eligible);
  ASSERT_EQ(before.reasons.size(), 1u);
  EXPECT_EQ(before.reasons[0].kind, Blocker::Kind::kRetentionActive);
  EXPECT_EQ(before.reasons[0].record_id, 7u);
  EXPECT_EQ(before.reasons[0].retention_until, kJun30);
  EXPECT_EQ(before.recheck_day, kJun30);
  EXPECT_TRUE(EvaluateEligibility(kJun30, r, {}).eligible);
  EXPECT_TRUE(EvaluateEligibility(kJun30 + 1, r, {}).eligible);
}

// The spec section 5 example: A until Jun 30, B until Dec 31.
TEST(Eligibility, SpecSection5Example) {
  const std::vector<RecordRetention> r = {{1, kJun30}, {2, kDec31}};
  Eligibility jul1 = EvaluateEligibility(kJul1, r, {});
  EXPECT_FALSE(jul1.eligible);
  ASSERT_EQ(jul1.reasons.size(), 1u);  // only B
  EXPECT_EQ(jul1.reasons[0].record_id, 2u);
  EXPECT_EQ(jul1.recheck_day, kDec31);
  EXPECT_EQ(jul1.ToString(), "POSTPONED RETENTION_ACTIVE(record=2, until=2027-12-31) recheck_day=2027-12-31");
  // Hold placed on A on Aug 1: on Dec 31 still postponed, now HOLD_ACTIVE.
  const std::vector<HoldInfo> h = {Hold(MidnightOf(kAug1), HoldScope::kRecord, 1, true)};
  Eligibility dec31 = EvaluateEligibility(kDec31, r, h);
  EXPECT_FALSE(dec31.eligible);
  ASSERT_EQ(dec31.reasons.size(), 1u);
  EXPECT_EQ(dec31.reasons[0].kind, Blocker::Kind::kHoldActive);
  EXPECT_EQ(dec31.reasons[0].hold_id, MidnightOf(kAug1));
  EXPECT_EQ(dec31.reasons[0].scope, HoldScope::kRecord);
  EXPECT_FALSE(dec31.recheck_day.has_value());
  EXPECT_TRUE(dec31.recheck_on_hold_release);
  // Releasing the hold authorizes at once.
  EXPECT_TRUE(EvaluateEligibility(kDec31, r, {Hold(MidnightOf(kAug1), HoldScope::kRecord, 1, false)}).eligible);
}

// Whole-subject rule: one record in retention postpones the whole subject.
TEST(Eligibility, OneRecordInRetentionPostponesTheWholeSubject) {
  const std::vector<RecordRetention> r = {{1, kJun30}, {2, kJun30}, {3, kDec31}};
  Eligibility e = EvaluateEligibility(kAug1, r, {});
  EXPECT_FALSE(e.eligible);
  ASSERT_EQ(e.reasons.size(), 1u);
  EXPECT_EQ(e.reasons[0].record_id, 3u);
}

TEST(Eligibility, ListsEveryBlockerInOrderAndUsesTheLatestRetention) {
  const std::vector<RecordRetention> r = {{9, kDec31}, {3, kAug1}, {5, kJun30}};
  const std::vector<HoldInfo> h = {Hold(40, HoldScope::kSubject, 0, true), Hold(20, HoldScope::kRecord, 3, true),
                                   Hold(30, HoldScope::kSubject, 0, false)};
  Eligibility e = EvaluateEligibility(kJul1, r, h);
  EXPECT_FALSE(e.eligible);
  ASSERT_EQ(e.reasons.size(), 4u);
  EXPECT_EQ(e.reasons[0].record_id, 3u);  // retention by record_id
  EXPECT_EQ(e.reasons[1].record_id, 9u);
  EXPECT_EQ(e.reasons[2].hold_id, 20);    // then active holds by hold_id; released 30 is not listed
  EXPECT_EQ(e.reasons[3].hold_id, 40);
  EXPECT_FALSE(e.recheck_day.has_value());  // a hold is active: recheck on release instead
  EXPECT_TRUE(e.recheck_on_hold_release);
  // Without holds the recheck day is the latest active retention_until.
  EXPECT_EQ(EvaluateEligibility(kJul1, r, {}).recheck_day, kDec31);
}

TEST(Eligibility, HoldOnlyAndRelease) {
  const std::vector<RecordRetention> expired = {{1, kJun30}};
  Eligibility held = EvaluateEligibility(kJul1, expired, {Hold(5, HoldScope::kSubject, 0, true)});
  EXPECT_FALSE(held.eligible);
  EXPECT_EQ(held.ToString(), "POSTPONED HOLD_ACTIVE(hold=5, scope=SUBJECT) recheck_on_hold_release");
  EXPECT_TRUE(EvaluateEligibility(kJul1, expired, {Hold(5, HoldScope::kSubject, 0, false)}).eligible);
}

}  // namespace
}  // namespace forgetlsm
