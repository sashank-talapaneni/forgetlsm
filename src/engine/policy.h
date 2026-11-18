// Eligibility engine (spec section 5): a pure function of today, the subject's records'
// retention and its holds. No I/O; Store::EvaluateEligibility feeds it the R and H
// entries read under the subject's exclusive lock.
//
//   Retention of a record is active while today < retention_until.
//   A hold (SUBJECT or RECORD scope) is active until released; any active hold blocks.
//   The subject is ELIGIBLE when every record's retention has expired and no hold is
//   active; otherwise POSTPONED (the whole subject, never part of it).
//   Reasons list EVERY blocker: RETENTION_ACTIVE (record_id, retention_until) for each
//   record in retention, by record_id, then HOLD_ACTIVE (hold_id, scope) for each active
//   hold, by hold_id.
//   recheck_day = the latest retention_until among active-retention records. If any hold
//   is active the request is rechecked when a hold is released instead, so recheck_day
//   is then empty and recheck_on_hold_release is true.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "engine/clock.h"
#include "engine/value_codec.h"

namespace forgetlsm {

struct RecordRetention {
  std::uint64_t record_id = 0;
  Day retention_until = 0;
};

struct HoldInfo {
  std::int64_t hold_id = 0;
  values::HoldValue value;
};

struct Blocker {
  enum class Kind { kRetentionActive, kHoldActive };
  Kind kind = Kind::kRetentionActive;
  std::uint64_t record_id = 0;  // RETENTION_ACTIVE: the record; HOLD_ACTIVE: the held record (0 = SUBJECT)
  Day retention_until = 0;      // RETENTION_ACTIVE only
  std::int64_t hold_id = 0;     // HOLD_ACTIVE only
  values::HoldScope scope = values::HoldScope::kSubject;  // HOLD_ACTIVE only
  friend bool operator==(const Blocker& a, const Blocker& b) {
    return a.kind == b.kind && a.record_id == b.record_id && a.retention_until == b.retention_until &&
           a.hold_id == b.hold_id && a.scope == b.scope;
  }
};

struct Eligibility {
  bool eligible = false;
  std::vector<Blocker> reasons;          // empty when eligible
  std::optional<Day> recheck_day;        // see the file comment
  bool recheck_on_hold_release = false;  // any hold active
  // e.g. "POSTPONED RETENTION_ACTIVE(record=..., until=2027-12-31) recheck_day=2027-12-31"
  std::string ToString() const;
};

Eligibility EvaluateEligibility(Day today, const std::vector<RecordRetention>& records,
                                const std::vector<HoldInfo>& holds);

}  // namespace forgetlsm
