// Child process for T8 (tests/erasure_keys_test.cpp). Not a test by itself.
//
//   forgetlsm_erasure_crash_child DB_DIR KEYS_DIR ENCRYPT(0|1) FAILPOINT LOG_DIR
//
// Creates subject S1 (CGPA 9.2 with a correction to 9.5: 3 versions; an advisory note:
// 1 version; retention expired) and S2 (one record) with the simulated clock at
// 2027-07-01, arms FAILPOINT to SIGKILL the process at its first hit, requests erasure of
// S1 and waits for the worker. Exits 0 only if the failpoint was never hit.
#include <signal.h>

#include <cstdio>
#include <string>

#include "engine/clock.h"
#include "engine/failpoint.h"
#include "engine/store.h"

int main(int argc, char** argv) {
  using namespace forgetlsm;
  if (argc != 6) {
    std::fprintf(stderr, "usage: %s DB_DIR KEYS_DIR ENCRYPT FAILPOINT LOG_DIR\n", argv[0]);
    return 2;
  }
#ifndef FL_FAILPOINTS
  std::fprintf(stderr, "erasure_crash_child: failpoints are compiled out\n");
  return 2;
#else
  const Day jan1 = DayFromCivil(2027, 1, 1);
  SimClock clock(DayFromCivil(2027, 7, 1));
  TxTimeSource tx(clock);
  StoreOptions o;
  o.encrypt = std::string(argv[3]) == "1";
  if (o.encrypt) o.keys_dir = argv[2];
  o.log_dir = argv[5];
  o.real_time_us = [] { return std::int64_t{1'800'000'000'000'000}; };
  auto store = Store::Open(argv[1], true, clock, tx, nullptr, o);
  if (!store.ok()) {
    std::fprintf(stderr, "open: %s\n", store.status().ToString().c_str());
    return 4;
  }
  Store& s = *store.value();
  auto cgpa = s.insert_record("S1", jan1, "CGPA=9.2", DayFromCivil(2027, 6, 30), 0);
  auto note = s.insert_record("S1", jan1, "NOTE=advisory", DayFromCivil(2027, 3, 31), 0);
  auto other = s.insert_record("S2", jan1, "CGPA=7.0", jan1, 0);
  if (!cgpa.ok() || !note.ok() || !other.ok()) return 5;
  if (!s.correct("S1", cgpa.value(), DayFromCivil(2027, 3, 1), kOpenValidEnd, "CGPA=9.5").ok()) return 5;
  failpoint::ArmCallback(argv[4], [](std::int64_t) { ::raise(SIGKILL); });
  auto id = s.request_erasure("S1");
  if (!id.ok()) return 6;
  s.WaitForErasureIdle();
  return 0;
#endif
}
