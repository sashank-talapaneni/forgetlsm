// Time for the engine (spec D2, D3, D4, D12).
//
//   Valid time       Day    = int32 days since 1970-01-01 (UTC); open end kOpenValidEnd.
//   Transaction time TxTime = int64 microseconds since the Unix epoch; open end kOpenTxEnd.
//
// Clock is injected: SimClock for tests, the demo and benchmarks, RealClock otherwise.
// TxTimeSource turns clock readings into commit times that are strictly increasing
// (D3): if the clock has not advanced (or went backwards), it returns previous + 1.
#pragma once

#include <cstdint>
#include <limits>
#include <mutex>
#include <string>
#include <string_view>

#include "engine/status.h"

namespace forgetlsm {

using Day = std::int32_t;
using TxTime = std::int64_t;

constexpr std::int64_t kMicrosPerDay = 86'400'000'000;
constexpr Day kOpenValidEnd = std::numeric_limits<Day>::max();
constexpr TxTime kOpenTxEnd = std::numeric_limits<TxTime>::max();
constexpr TxTime kNoTxTime = std::numeric_limits<TxTime>::min();  // "nothing committed yet"
// Days whose midnight fits in int64 microseconds (about +-292,000 years).
constexpr Day kMaxSimDay = static_cast<Day>(std::numeric_limits<std::int64_t>::max() / 86'400'000'000);
constexpr Day kMinSimDay = -kMaxSimDay;

// floor(us / kMicrosPerDay), also for negative values.
Day DayOf(std::int64_t micros);
// Microseconds at midnight UTC of a day.
constexpr std::int64_t MidnightOf(Day day) { return static_cast<std::int64_t>(day) * kMicrosPerDay; }

// Proleptic Gregorian calendar <-> day number (1970-01-01 = 0).
Day DayFromCivil(int year, unsigned month, unsigned day);
// "YYYY-MM-DD"; kOpenValidEnd prints as "open".
std::string FormatDay(Day day);
// Strict "YYYY-MM-DD" (4-digit year, real calendar date).
Result<Day> ParseDay(std::string_view text);

class Clock {
 public:
  virtual ~Clock() = default;
  virtual std::int64_t now_micros() const = 0;
  Day today() const { return DayOf(now_micros()); }
};

// Simulated clock: midnight UTC of its current day; days move only when told.
class SimClock final : public Clock {
 public:
  // start_day is clamped to [kMinSimDay, kMaxSimDay].
  explicit SimClock(Day start_day);
  std::int64_t now_micros() const override;
  Day day() const;
  // n >= 0; fails (and does not move) on a negative n or past kMaxSimDay.
  Status advance_days(std::int32_t n);
  // Any day in [kMinSimDay, kMaxSimDay], also backwards (tests use it to exercise
  // TxTimeSource); fails and does not move otherwise.
  Status set_day(Day day);

 private:
  mutable std::mutex mu_;
  Day day_;
};

// System clock (std::chrono::system_clock) in microseconds.
class RealClock final : public Clock {
 public:
  std::int64_t now_micros() const override;
};

// One transaction time per commit, strictly increasing (D3).
class TxTimeSource {
 public:
  // floor: the last transaction time already committed (kNoTxTime if none); every
  // value returned is greater than it.
  explicit TxTimeSource(const Clock& clock, TxTime floor = kNoTxTime)
      : clock_(clock), last_(floor) {}
  TxTime next();
  TxTime last() const;
  // Raises the last value to `floor` if it is higher (never lowers it). Store::Open
  // calls this with the highest transaction time stored (ADR-9 item 1).
  void raise_floor(TxTime floor);

 private:
  const Clock& clock_;
  mutable std::mutex mu_;
  TxTime last_;
};

}  // namespace forgetlsm
