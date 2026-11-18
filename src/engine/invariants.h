// Invariants I1-I4 of spec section 4, checked against the reference model (test T3).
//
//   I1  For one record and any k, the versions whose transaction interval contains k
//       have pairwise disjoint valid intervals.
//   I2  A closed transaction interval (tx_end not the open end) is never modified again:
//       every closed version equals its snapshot in State::closed_log, and the log
//       holds exactly the closed versions.
//   I3  tx_start < tx_end for every version.
//   I4  Per subject, version_count (the S entry) equals the number of stored versions
//       (the V entries).
//
// Returns OK, or ERROR with a message naming the invariant ("I1: ...") and the versions.
#pragma once

#include "engine/model.h"
#include "engine/status.h"

namespace forgetlsm {

Status check_invariants(const ReferenceModel& model);

}  // namespace forgetlsm
