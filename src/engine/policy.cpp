#include "engine/policy.h"

#include <algorithm>

namespace forgetlsm {

Eligibility EvaluateEligibility(Day today, const std::vector<RecordRetention>& records,
                                const std::vector<HoldInfo>& holds) {
  Eligibility e;
  std::vector<RecordRetention> recs = records;
  std::sort(recs.begin(), recs.end(),
            [](const RecordRetention& a, const RecordRetention& b) { return a.record_id < b.record_id; });
  std::optional<Day> latest;
  for (const RecordRetention& r : recs) {
    if (today < r.retention_until) {  // retention active (spec section 5)
      Blocker b;
      b.kind = Blocker::Kind::kRetentionActive;
      b.record_id = r.record_id;
      b.retention_until = r.retention_until;
      e.reasons.push_back(b);
      latest = latest ? std::max(*latest, r.retention_until) : r.retention_until;
    }
  }
  std::vector<HoldInfo> hs = holds;
  std::sort(hs.begin(), hs.end(), [](const HoldInfo& a, const HoldInfo& b) { return a.hold_id < b.hold_id; });
  for (const HoldInfo& h : hs) {
    if (!h.value.active()) continue;
    Blocker b;
    b.kind = Blocker::Kind::kHoldActive;
    b.hold_id = h.hold_id;
    b.scope = h.value.scope;
    b.record_id = h.value.record_id;
    e.reasons.push_back(b);
    e.recheck_on_hold_release = true;
  }
  e.eligible = e.reasons.empty();
  if (!e.recheck_on_hold_release) e.recheck_day = latest;
  return e;
}

std::string Eligibility::ToString() const {
  if (eligible) return "ELIGIBLE";
  std::string out = "POSTPONED";
  for (const Blocker& b : reasons) {
    if (b.kind == Blocker::Kind::kRetentionActive) {
      out += " RETENTION_ACTIVE(record=" + std::to_string(b.record_id) + ", until=" + FormatDay(b.retention_until) + ")";
    } else {
      out += " HOLD_ACTIVE(hold=" + std::to_string(b.hold_id) + ", scope=" + values::HoldScopeName(b.scope) +
             (b.scope == values::HoldScope::kRecord ? ", record=" + std::to_string(b.record_id) : "") + ")";
    }
  }
  if (recheck_day) out += " recheck_day=" + FormatDay(*recheck_day);
  if (recheck_on_hold_release) out += " recheck_on_hold_release";
  return out;
}

}  // namespace forgetlsm
