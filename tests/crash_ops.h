// Shared by the T4 crash child and the parent test: the clock start and the operation
// mix, so both sides generate the identical operation sequence for a seed.
#pragma once

#include "engine/clock.h"
#include "engine/opgen.h"

namespace forgetlsm::testing {

inline const Day kCrashStartDay = DayFromCivil(2027, 1, 1);

// Mostly corrections (T4 kills "during corrections"), on few subjects so records grow.
inline OpGenOptions CrashOpOptions() {
  OpGenOptions o;
  o.num_subjects = 4;
  o.insert_percent = 10;
  o.advance_percent = 3;
  o.error_percent = 2;
  return o;
}

}  // namespace forgetlsm::testing
