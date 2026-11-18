// Named failpoints for tests (Prompt 4; the SIGKILL crash test of Prompt 5 builds on it).
//
// Compiled in only when the CMake option FL_FAILPOINTS is ON (default ON, OFF for
// CMAKE_BUILD_TYPE=Release). When it is OFF, FL_FAILPOINT expands to nothing and the
// engine contains no failpoint code at all. When it is ON but nothing is armed, a hit
// costs one relaxed atomic load.
//
// A test arms a failpoint by name with one action:
//   ArmError(name, status)  the hit returns `status` from the enclosing engine function
//   ArmThrow(name)          the hit throws FailpointThrow (an engine bug simulated as an
//                           exception; locks are released by their guards)
//   ArmPause(name)          the hitting thread blocks until Release(name); a test waits
//                           for it with WaitUntilPaused(name)
//   ArmCallback(name, fn)   the hit calls fn(context) and continues (observation only)
// `times` limits how many hits fire (-1 = every hit). Disarm(name) / DisarmAll() stop it.
// Every hit of an armed failpoint is counted (HitCount), fired or not.
//
// Failpoints in the store (context = the commit's transaction time T, or 0 before T):
//   insert.before_build   insert_record, after validation and with the external-ID and
//   correct.before_build  subject locks held (correct: subject lock only), before the
//                         commit mutex is taken and before T is drawn.
//                         An error here writes nothing and draws no T.
//   insert.after_build    inside the commit mutex: T drawn and the WriteBatch fully built,
//   correct.after_build   immediately before DB::Write. An error here writes nothing;
//                         T is used up (a gap in transaction times, allowed by D3).
//   insert.after_write    inside the commit mutex, immediately after DB::Write returned
//   correct.after_write   OK. The commit is durable in RocksDB's view; an error here makes
//                         the caller see a failure although the write is entirely
//                         present. A pause here holds the commit mutex (blocks all writers).
// A pause at a *.before_build point holds the subject stripe exclusively (and, for
// insert, the external-ID stripe): readers and writers of that stripe wait, others run.
#pragma once

#include <cstdint>
#include <functional>
#include <stdexcept>
#include <string>

#include "engine/status.h"

namespace forgetlsm::failpoint {

struct FailpointThrow : std::runtime_error {
  explicit FailpointThrow(const std::string& name) : std::runtime_error("failpoint " + name) {}
};

void ArmError(const std::string& name, Status status, int times = -1);
void ArmThrow(const std::string& name, int times = -1);
void ArmPause(const std::string& name, int times = -1);
void ArmCallback(const std::string& name, std::function<void(std::int64_t)> fn, int times = -1);
void Disarm(const std::string& name);  // also releases threads paused at it
void DisarmAll();                      // also releases every paused thread

// Waits until at least one thread is paused at `name`; false after timeout_ms.
bool WaitUntilPaused(const std::string& name, int timeout_ms = 10000);
// Lets every thread paused at `name` continue and disarms it.
void Release(const std::string& name);
// Hits of `name` since it was last armed.
int HitCount(const std::string& name);

// Called by FL_FAILPOINT. Returns OK unless an armed error action fires.
Status Hit(const char* name, std::int64_t context);

}  // namespace forgetlsm::failpoint

#ifdef FL_FAILPOINTS
// In a function returning Status or Result<T>: returns the armed error, if any.
#define FL_FAILPOINT(name, context)                                                   \
  do {                                                                                \
    ::forgetlsm::Status fl_fp_status_ = ::forgetlsm::failpoint::Hit((name), (context)); \
    if (!fl_fp_status_.ok()) return fl_fp_status_;                                    \
  } while (0)
#else
#define FL_FAILPOINT(name, context) \
  do {                              \
  } while (0)
#endif
