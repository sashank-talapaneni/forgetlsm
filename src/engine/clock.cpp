#include "engine/clock.h"

#include <chrono>
#include <cstdio>

namespace forgetlsm {

Day DayOf(std::int64_t micros) {
  std::int64_t q = micros / kMicrosPerDay;
  if (micros % kMicrosPerDay < 0) --q;
  return static_cast<Day>(q);
}

// Howard Hinnant's days_from_civil / civil_from_days.
Day DayFromCivil(int year, unsigned month, unsigned day) {
  int y = year - (month <= 2 ? 1 : 0);
  int era = (y >= 0 ? y : y - 399) / 400;
  unsigned yoe = static_cast<unsigned>(y - era * 400);
  unsigned doy = (153 * (month > 2 ? month - 3 : month + 9) + 2) / 5 + day - 1;
  unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return static_cast<Day>(era * 146097 + static_cast<int>(doe) - 719468);
}

namespace {
void CivilFromDay(Day z0, int* year, unsigned* month, unsigned* day) {
  int z = z0 + 719468;
  int era = (z >= 0 ? z : z - 146096) / 146097;
  unsigned doe = static_cast<unsigned>(z - era * 146097);
  unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  int y = static_cast<int>(yoe) + era * 400;
  unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  unsigned mp = (5 * doy + 2) / 153;
  *day = doy - (153 * mp + 2) / 5 + 1;
  *month = mp < 10 ? mp + 3 : mp - 9;
  *year = y + (*month <= 2 ? 1 : 0);
}
}  // namespace

std::string FormatDay(Day day) {
  if (day == kOpenValidEnd) return "open";
  int y;
  unsigned m, d;
  CivilFromDay(day, &y, &m, &d);
  char buf[32];
  std::snprintf(buf, sizeof buf, "%04d-%02u-%02u", y, m, d);
  return buf;
}

Result<Day> ParseDay(std::string_view t) {
  auto bad = [&] { return Status::Error("invalid date \"" + std::string(t) + "\", want YYYY-MM-DD"); };
  if (t.size() != 10 || t[4] != '-' || t[7] != '-') return bad();
  auto digits = [&](std::size_t pos, std::size_t n, int* out) {
    int v = 0;
    for (std::size_t i = pos; i < pos + n; ++i) {
      if (t[i] < '0' || t[i] > '9') return false;
      v = v * 10 + (t[i] - '0');
    }
    *out = v;
    return true;
  };
  int y, m, d;
  if (!digits(0, 4, &y) || !digits(5, 2, &m) || !digits(8, 2, &d)) return bad();
  if (m < 1 || m > 12 || d < 1) return bad();
  Day day = DayFromCivil(y, static_cast<unsigned>(m), static_cast<unsigned>(d));
  int ry;
  unsigned rm, rd;
  CivilFromDay(day, &ry, &rm, &rd);
  if (ry != y || static_cast<int>(rm) != m || static_cast<int>(rd) != d) return bad();  // e.g. Feb 30
  return day;
}

SimClock::SimClock(Day start_day)
    : day_(start_day < kMinSimDay ? kMinSimDay : (start_day > kMaxSimDay ? kMaxSimDay : start_day)) {}

std::int64_t SimClock::now_micros() const {
  std::lock_guard<std::mutex> lock(mu_);
  return MidnightOf(day_);
}

Day SimClock::day() const {
  std::lock_guard<std::mutex> lock(mu_);
  return day_;
}

Status SimClock::advance_days(std::int32_t n) {
  std::lock_guard<std::mutex> lock(mu_);
  if (n < 0) return Status::Error("advance_days: negative day count");
  if (day_ > kMaxSimDay - n) return Status::Error("advance_days: past the last representable day");
  day_ += n;
  return Status::Ok();
}

Status SimClock::set_day(Day day) {
  std::lock_guard<std::mutex> lock(mu_);
  if (day < kMinSimDay || day > kMaxSimDay) return Status::Error("set_day: day out of range");
  day_ = day;
  return Status::Ok();
}

std::int64_t RealClock::now_micros() const {
  return std::chrono::duration_cast<std::chrono::microseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

TxTime TxTimeSource::next() {
  std::int64_t now = clock_.now_micros();
  std::lock_guard<std::mutex> lock(mu_);
  last_ = (last_ == kNoTxTime || now > last_) ? now : last_ + 1;
  return last_;
}

void TxTimeSource::raise_floor(TxTime floor) {
  std::lock_guard<std::mutex> lock(mu_);
  if (last_ == kNoTxTime || floor > last_) last_ = floor;
}

TxTime TxTimeSource::last() const {
  std::lock_guard<std::mutex> lock(mu_);
  return last_;
}

}  // namespace forgetlsm
