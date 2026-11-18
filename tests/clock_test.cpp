// Clock, SimClock, RealClock, TxTimeSource and day helpers (spec D2, D3, D12).
#include "engine/clock.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <limits>

namespace forgetlsm {
namespace {

TEST(DayHelpers, DayOfIsFloorDivision) {
  EXPECT_EQ(DayOf(0), 0);
  EXPECT_EQ(DayOf(kMicrosPerDay - 1), 0);
  EXPECT_EQ(DayOf(kMicrosPerDay), 1);
  EXPECT_EQ(DayOf(-1), -1);  // floor, not truncation
  EXPECT_EQ(DayOf(-kMicrosPerDay), -1);
  EXPECT_EQ(DayOf(-kMicrosPerDay - 1), -2);
}

TEST(DayHelpers, CivilDatesMatchKnownDayNumbers) {
  EXPECT_EQ(DayFromCivil(1970, 1, 1), 0);
  EXPECT_EQ(DayFromCivil(2027, 1, 1), 20819);
  EXPECT_EQ(DayFromCivil(2027, 3, 1), 20878);
  EXPECT_EQ(DayFromCivil(2027, 3, 10), 20887);
  EXPECT_EQ(DayFromCivil(2027, 6, 30), 20999);
  EXPECT_EQ(DayFromCivil(2024, 2, 29), 19782);  // leap day
  EXPECT_EQ(DayFromCivil(1969, 12, 31), -1);
  EXPECT_EQ(MidnightOf(20887), 1804636800000000);  // 2027-03-10, as in docs/trace-schema.md
}

TEST(DayHelpers, FormatAndParseRoundTrip) {
  EXPECT_EQ(FormatDay(20819), "2027-01-01");
  EXPECT_EQ(FormatDay(-1), "1969-12-31");
  EXPECT_EQ(FormatDay(kOpenValidEnd), "open");
  for (Day d : {-1000, -1, 0, 19782, 20819, 20999, 40000}) {
    auto parsed = ParseDay(FormatDay(d));
    ASSERT_TRUE(parsed.ok()) << d;
    EXPECT_EQ(parsed.value(), d);
  }
}

TEST(DayHelpers, ParseRejectsMalformedDates) {
  for (const char* bad : {"", "2027-1-01", "2027-13-01", "2027-02-29", "2027-00-10", "2027-01-32",
                          "20270101", "2027-01-01x", "abcd-ef-gh", "open"}) {
    EXPECT_FALSE(ParseDay(bad).ok()) << bad;
  }
  EXPECT_TRUE(ParseDay("2024-02-29").ok());
}

TEST(SimClock, ReturnsMidnightOfCurrentDay) {
  SimClock clock(20819);
  EXPECT_EQ(clock.now_micros(), 20819 * kMicrosPerDay);
  EXPECT_EQ(clock.today(), 20819);
  EXPECT_EQ(clock.day(), 20819);
}

TEST(SimClock, AdvanceAndSetDay) {
  SimClock clock(20819);
  ASSERT_TRUE(clock.advance_days(68).ok());
  EXPECT_EQ(clock.today(), 20887);
  EXPECT_EQ(clock.now_micros(), MidnightOf(20887));
  ASSERT_TRUE(clock.advance_days(0).ok());
  EXPECT_EQ(clock.today(), 20887);
  ASSERT_TRUE(clock.set_day(20000).ok());  // going backwards is allowed for a test clock
  EXPECT_EQ(clock.today(), 20000);
}

TEST(SimClock, AdvanceRejectsNegativeAndOverflow) {
  SimClock clock(20819);
  EXPECT_FALSE(clock.advance_days(-1).ok());
  EXPECT_EQ(clock.today(), 20819);
  ASSERT_TRUE(clock.set_day(kMaxSimDay - 1).ok());
  EXPECT_FALSE(clock.advance_days(2).ok());
  EXPECT_EQ(clock.today(), kMaxSimDay - 1);
  ASSERT_TRUE(clock.advance_days(1).ok());
  EXPECT_EQ(clock.today(), kMaxSimDay);
  EXPECT_GT(clock.now_micros(), 0);  // midnight still fits in int64
}

TEST(SimClock, SetDayRejectsDaysWhoseMidnightOverflows) {
  SimClock clock(20819);
  EXPECT_FALSE(clock.set_day(std::numeric_limits<Day>::max() - 1).ok());
  EXPECT_FALSE(clock.set_day(kMaxSimDay + 1).ok());
  EXPECT_FALSE(clock.set_day(kMinSimDay - 1).ok());
  EXPECT_EQ(clock.today(), 20819);
  ASSERT_TRUE(clock.set_day(kMinSimDay).ok());
  EXPECT_EQ(clock.today(), kMinSimDay);
  EXPECT_EQ(kMaxSimDay, 106751991);
}

TEST(RealClock, ReturnsSystemTimeInMicros) {
  RealClock clock;
  auto sys_us = [] {
    return std::chrono::duration_cast<std::chrono::microseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
  };
  std::int64_t before = sys_us();
  std::int64_t got = clock.now_micros();
  std::int64_t after = sys_us();
  EXPECT_LE(before, got);
  EXPECT_LE(got, after);
  EXPECT_EQ(clock.today(), DayOf(got));
}

TEST(TxTimeSource, FirstValueIsClockValue) {
  SimClock clock(20819);
  TxTimeSource tx(clock);
  EXPECT_EQ(tx.last(), kNoTxTime);
  EXPECT_EQ(tx.next(), MidnightOf(20819));
  EXPECT_EQ(tx.last(), MidnightOf(20819));
}

TEST(TxTimeSource, TiesGivePreviousPlusOne) {
  SimClock clock(20819);
  TxTimeSource tx(clock);
  TxTime t0 = tx.next();
  EXPECT_EQ(tx.next(), t0 + 1);
  EXPECT_EQ(tx.next(), t0 + 2);
}

TEST(TxTimeSource, FollowsClockWhenItAdvances) {
  SimClock clock(20819);
  TxTimeSource tx(clock);
  tx.next();
  tx.next();
  ASSERT_TRUE(clock.advance_days(1).ok());
  EXPECT_EQ(tx.next(), MidnightOf(20820));
}

TEST(TxTimeSource, ClockGoingBackwardsStillIncreases) {
  SimClock clock(20887);
  TxTimeSource tx(clock);
  TxTime t0 = tx.next();
  ASSERT_TRUE(clock.set_day(20819).ok());
  EXPECT_EQ(tx.next(), t0 + 1);
  EXPECT_EQ(tx.next(), t0 + 2);
  ASSERT_TRUE(clock.set_day(20888).ok());
  EXPECT_EQ(tx.next(), MidnightOf(20888));
}

TEST(TxTimeSource, StartAfterRestoresFloor) {
  // Used after a restart: the next value must exceed the last committed one.
  SimClock clock(20819);
  TxTimeSource tx(clock, MidnightOf(20900));
  EXPECT_EQ(tx.next(), MidnightOf(20900) + 1);
}

TEST(TxTimeSource, StrictlyIncreasingOverManyCalls) {
  SimClock clock(20819);
  TxTimeSource tx(clock);
  TxTime prev = tx.next();
  for (int i = 0; i < 10000; ++i) {
    if (i % 7 == 0) {  // forwards and backwards
      ASSERT_TRUE(clock.set_day(20819 + (i % 5)).ok());
    }
    TxTime t = tx.next();
    ASSERT_GT(t, prev);
    prev = t;
  }
}

}  // namespace
}  // namespace forgetlsm
