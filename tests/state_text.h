// Canonical text of the whole bitemporal state, for comparing the RocksDB store with
// the reference model (concurrency and failpoint tests). Subjects by external ID,
// records by record_id, versions by version_id; tokens are random and left out.
#pragma once

#include <string>

#include "engine/bitemporal.h"
#include "engine/model.h"
#include "engine/status.h"
#include "engine/store.h"

namespace forgetlsm::testing {

inline std::string SubjectLine(const std::string& ext, TxTime created, std::uint64_t records,
                               std::uint64_t versions) {
  return "subject " + ext + " created=" + std::to_string(created) + " records=" +
         std::to_string(records) + " versions=" + std::to_string(versions) + "\n";
}
inline std::string RecordLine(std::uint64_t rid, Day retention, int policy_class) {
  return "  record " + std::to_string(rid) + " retention=" + std::to_string(retention) +
         " class=" + std::to_string(policy_class) + "\n";
}

inline std::string StateText(const ReferenceModel& model) {
  std::string out;
  for (const auto& [ext, s] : model.state().subjects) {
    out += SubjectLine(ext, s.created_tx, s.record_count, s.version_count);
    for (const auto& [rid, r] : s.records) {
      out += RecordLine(rid, r.retention_until, r.policy_class);
      for (const auto& [vid, v] : r.versions) out += "    " + FormatVersion(v) + "\n";
    }
  }
  return out;
}

// On a read error returns "ERROR: ..." (never equal to a model's text).
inline std::string StateText(const Store& store) {
  auto dump = store.DumpAll();
  if (!dump.ok()) return "ERROR: " + dump.status().ToString();
  std::string out;
  for (const auto& d : dump.value()) {
    out += SubjectLine(d.external_id, d.s.created_tx, d.s.record_count, d.s.version_count);
    for (const auto& [rid, versions] : d.records) {
      auto r = d.retention.find(rid);
      out += r == d.retention.end() ? "  record " + std::to_string(rid) + " NO R ENTRY\n"
                                    : RecordLine(rid, r->second.retention_until,
                                                 r->second.policy_class);
      for (const auto& v : versions) out += "    " + FormatVersion(v) + "\n";
    }
  }
  return out;
}

}  // namespace forgetlsm::testing
