#include "engine/invariants.h"

#include <algorithm>
#include <string>
#include <vector>

namespace forgetlsm {

namespace {

// I1. The set of versions believed at k only changes at tx boundaries, and two
// half-open transaction intervals share some k exactly when they overlap; the first
// shared k is max(tx_start), itself a boundary. So "for every k at every boundary,
// believed versions are pairwise disjoint in valid time" is checked as: no two versions
// overlap in both transaction and valid time. Versions are sorted by tx_start so the
// inner loop stops at the first one starting after x's tx_end.
Status CheckI1(const std::string& ext, const ReferenceModel::Record& record) {
  std::vector<const Version*> vs;
  for (const auto& [id, v] : record.versions) vs.push_back(&v);
  std::sort(vs.begin(), vs.end(), [](const Version* a, const Version* b) {
    return a->tx_start < b->tx_start || (a->tx_start == b->tx_start && a->version_id < b->version_id);
  });
  for (std::size_t i = 0; i < vs.size(); ++i) {
    const Version& x = *vs[i];
    for (std::size_t j = i + 1; j < vs.size() && vs[j]->tx_start < x.tx_end; ++j) {
      const Version& y = *vs[j];
      bool tx_overlap = x.tx_start < y.tx_end && y.tx_start < x.tx_end;
      bool valid_overlap = x.valid_start < y.valid_end && y.valid_start < x.valid_end;
      if (tx_overlap && valid_overlap) {
        TxTime k = std::max(x.tx_start, y.tx_start);
        return Status::Error("I1: subject " + ext + " record " + std::to_string(record.record_id) +
                             " at k=" + std::to_string(k) + " has overlapping valid intervals: [" +
                             FormatVersion(x) + "] and [" + FormatVersion(y) + "]");
      }
    }
  }
  return Status::Ok();
}

}  // namespace

Status check_invariants(const ReferenceModel& model) {
  const ReferenceModel::State& st = model.state();

  // Pass 1: I3, and I2 for every version (a reopened or edited closed version is
  // reported as I2, even if it also breaks I1).
  std::size_t closed_in_state = 0;
  for (const auto& [ext, subject] : st.subjects) {
    for (const auto& [rid, record] : subject.records) {
      for (const auto& [vid, v] : record.versions) {
        if (!(v.tx_start < v.tx_end)) {
          return Status::Error("I3: subject " + ext + " version has tx_start >= tx_end: [" +
                               FormatVersion(v) + "]");
        }
        if (v.tx_end != kOpenTxEnd) {
          ++closed_in_state;
          auto snap = st.closed_log.find(vid);
          if (snap == st.closed_log.end()) {
            return Status::Error("I2: subject " + ext + " closed version not in the closed log: [" +
                                 FormatVersion(v) + "]");
          }
          if (snap->second != v) {
            return Status::Error("I2: subject " + ext + " closed version was modified: was [" +
                                 FormatVersion(snap->second) + "], now [" + FormatVersion(v) + "]");
          }
        }
      }
    }
  }
  if (closed_in_state != st.closed_log.size()) {
    // Some logged closed version is gone or was reopened; name it.
    for (const auto& [vid, snap] : st.closed_log) {
      bool still_closed = false;
      for (const auto& [ext, subject] : st.subjects) {
        auto r = subject.records.find(snap.record_id);
        if (r == subject.records.end()) continue;
        auto v = r->second.versions.find(vid);
        if (v != r->second.versions.end() && v->second.tx_end != kOpenTxEnd) still_closed = true;
      }
      if (!still_closed) {
        return Status::Error("I2: closed version was removed or reopened: [" + FormatVersion(snap) +
                             "]");
      }
    }
    return Status::Error("I2: closed log size " + std::to_string(st.closed_log.size()) +
                         " differs from closed versions stored " + std::to_string(closed_in_state));
  }

  // Pass 2: I1 per record, I4 per subject.
  for (const auto& [ext, subject] : st.subjects) {
    std::uint64_t stored = 0;
    for (const auto& [rid, record] : subject.records) {
      stored += record.versions.size();
      Status i1 = CheckI1(ext, record);
      if (!i1.ok()) return i1;
    }
    if (subject.version_count != stored) {
      return Status::Error("I4: subject " + ext + " version_count " +
                           std::to_string(subject.version_count) + " but " + std::to_string(stored) +
                           " versions stored");
    }
  }
  return Status::Ok();
}

}  // namespace forgetlsm
