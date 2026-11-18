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

#include <cstdint>
#include <map>

#include "engine/model.h"
#include "engine/status.h"
#include "engine/store.h"

namespace forgetlsm {

Status check_invariants(const ReferenceModel::State& state);
Status check_invariants(const ReferenceModel& model);

// The same invariants on the RocksDB store, read back through Store::DumpAll().
// I2 needs history: the checker remembers every closed version the first time it
// sees it and, on every later Check, requires it to be unchanged and still present.
// I4 also requires the V entries to name exactly the stored versions, and the S
// record_count to equal the number of records and of R entries.
class StoreInvariantChecker {
 public:
  Status Check(const Store& store);

 private:
  std::map<std::uint64_t, Version> closed_log_;
};

}  // namespace forgetlsm
