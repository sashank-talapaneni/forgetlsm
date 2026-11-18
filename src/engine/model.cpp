#include "engine/model.h"

#include <algorithm>
#include <cstdio>
#include <utility>

namespace forgetlsm {

namespace {

constexpr std::size_t kMaxExternalIdBytes = 64;  // ADR-2 item 3

std::string FormatTx(TxTime t) { return t == kOpenTxEnd ? "open" : std::to_string(t); }

}  // namespace

std::string FormatVersion(const Version& v) {
  return v.payload + " | valid " + FormatDay(v.valid_start) + ".." + FormatDay(v.valid_end) +
         " | tx " + FormatTx(v.tx_start) + ".." + FormatTx(v.tx_end) + " | id " +
         std::to_string(v.version_id) + " rec " + std::to_string(v.record_id);
}

ReferenceModel::ReferenceModel(const Clock& clock, TxTimeSource& tx, ModelOptions options)
    : clock_(clock), tx_(tx), options_(options) {
  options_.max_versions_per_commit =
      std::clamp(options_.max_versions_per_commit, 1, kMaxVersionsPerCommit);
}

Result<const ReferenceModel::Record*> ReferenceModel::FindRecord(const std::string& external_id,
                                                                 std::uint64_t record_id) const {
  auto s = state_.subjects.find(external_id);
  if (s == state_.subjects.end()) return Status::NotFound("unknown subject");
  auto r = s->second.records.find(record_id);
  if (r == s->second.records.end()) return Status::NotFound("unknown record");
  return &r->second;
}

Result<std::uint64_t> ReferenceModel::insert_record(const std::string& external_id,
                                                    Day valid_from, const std::string& payload,
                                                    Day retention_until,
                                                    std::uint8_t policy_class) {
  if (external_id.empty() || external_id.size() > kMaxExternalIdBytes) {
    return Status::Error("external ID must be 1 to 64 bytes");
  }
  if (!(valid_from < kOpenValidEnd)) {
    return Status::InvalidInterval("valid_from must be before the open end");
  }
  // One commit, one transaction time (D3). Ordinal 0, so record_id = version_id.
  const TxTime t = tx_.next();
  const std::uint64_t id = MakeVersionId(t, 0);

  auto it = state_.subjects.find(external_id);
  if (it == state_.subjects.end()) {
    Subject s;
    s.external_id = external_id;
    s.created_tx = t;
    it = state_.subjects.emplace(external_id, std::move(s)).first;
  }
  Subject& subject = it->second;

  Record record;
  record.record_id = id;
  record.retention_until = retention_until;
  record.policy_class = policy_class;
  Version v;
  v.record_id = id;
  v.version_id = id;
  v.valid_start = valid_from;
  v.valid_end = kOpenValidEnd;
  v.tx_start = t;
  v.tx_end = kOpenTxEnd;
  v.payload = payload;
  record.versions.emplace(id, std::move(v));
  subject.records.emplace(id, std::move(record));
  subject.record_count += 1;
  subject.version_count += 1;
  return id;
}

Result<std::vector<std::uint64_t>> ReferenceModel::correct(const std::string& external_id,
                                                           std::uint64_t record_id,
                                                           Day valid_from, Day valid_to,
                                                           const std::string& payload) {
  const Day a = valid_from;
  const Day e = valid_to;
  auto found = FindRecord(external_id, record_id);
  if (!found.ok()) return found.status();
  if (!(a < e)) return Status::InvalidInterval("valid_from must be before valid_to");
  const Record& current = *found.value();

  // Step 2: the believed set B, every version whose tx_end is the open end,
  // walked by valid_start ascending (ADR-5 item 1).
  std::vector<const Version*> believed;
  for (const auto& [id, v] : current.versions) {
    if (v.tx_end == kOpenTxEnd) believed.push_back(&v);
  }
  std::sort(believed.begin(), believed.end(), [](const Version* x, const Version* y) {
    return x->valid_start < y->valid_start ||
           (x->valid_start == y->valid_start && x->version_id < y->version_id);
  });

  // Step 3 overlap test: b.valid_start < e and b.valid_end > a.
  std::vector<const Version*> overlapping;
  for (const Version* b : believed) {
    if (b->valid_start < e && b->valid_end > a) overlapping.push_back(b);
  }

  // Count the versions this commit writes before drawing T (ADR-5 items 3 and 5).
  int needed = 1;  // the new version (step 4)
  for (const Version* b : overlapping) {
    if (b->valid_start < a) ++needed;  // left remainder
    if (b->valid_end > e) ++needed;    // right remainder
  }
  if (needed > options_.max_versions_per_commit) {
    return Status::TooManyVersions("commit needs " + std::to_string(needed) + " versions, limit " +
                                   std::to_string(options_.max_versions_per_commit));
  }

  // Apply to a copy of the record and swap it in at the end (atomic: a WriteBatch
  // in the store).
  const TxTime t = tx_.next();
  Record working = current;
  std::vector<Version> newly_closed;
  std::vector<std::uint64_t> new_ids;
  int ordinal = 0;
  auto write_new = [&](Day vs, Day ve, const std::string& p) {
    Version n;
    n.record_id = record_id;
    n.version_id = MakeVersionId(t, ordinal++);
    n.valid_start = vs;
    n.valid_end = ve;
    n.tx_start = t;
    n.tx_end = kOpenTxEnd;
    n.payload = p;
    new_ids.push_back(n.version_id);
    working.versions.emplace(n.version_id, std::move(n));
  };

  for (const Version* b : overlapping) {
    // (a) rewrite b with tx_end = T.
    Version& closed = working.versions.at(b->version_id);
    closed.tx_end = t;
    newly_closed.push_back(closed);
    // (b) left remainder with b's payload, valid [b.valid_start, a).
    if (b->valid_start < a) write_new(b->valid_start, a, b->payload);
    // (c) right remainder with b's payload, valid [e, b.valid_end).
    if (b->valid_end > e) write_new(e, b->valid_end, b->payload);
  }
  // Step 4: the new version, valid [a, e).
  write_new(a, e, payload);

  // Step 5: counts; then commit.
  Subject& subject = state_.subjects.at(external_id);
  subject.version_count += new_ids.size();
  subject.records.at(record_id) = std::move(working);
  for (Version& v : newly_closed) state_.closed_log.emplace(v.version_id, std::move(v));
  return new_ids;
}

Result<Version> ReferenceModel::read_current(const std::string& external_id,
                                             std::uint64_t record_id) const {
  return read_valid_at(external_id, record_id, clock_.today());
}

Result<Version> ReferenceModel::read_valid_at(const std::string& external_id,
                                              std::uint64_t record_id, Day v) const {
  auto found = FindRecord(external_id, record_id);
  if (!found.ok()) return found.status();
  for (const auto& [id, x] : found.value()->versions) {
    if (x.tx_end == kOpenTxEnd && x.valid_start <= v && v < x.valid_end) return x;
  }
  return Status::NotFound("no believed version valid at " + FormatDay(v));
}

Result<std::vector<Version>> ReferenceModel::read_known_at(const std::string& external_id,
                                                           std::uint64_t record_id,
                                                           TxTime k) const {
  auto found = FindRecord(external_id, record_id);
  if (!found.ok()) return found.status();
  std::vector<Version> out;
  for (const auto& [id, x] : found.value()->versions) {
    if (x.tx_start <= k && k < x.tx_end) out.push_back(x);
  }
  return out;
}

Result<std::vector<Version>> ReferenceModel::read_bitemporal(const std::string& external_id,
                                                             std::uint64_t record_id, Day v,
                                                             TxTime k) const {
  auto found = FindRecord(external_id, record_id);
  if (!found.ok()) return found.status();
  std::vector<Version> out;
  for (const auto& [id, x] : found.value()->versions) {
    if (Matches(x, v, k)) out.push_back(x);
  }
  return out;
}

Result<std::vector<Version>> ReferenceModel::history(const std::string& external_id,
                                                     std::uint64_t record_id) const {
  auto found = FindRecord(external_id, record_id);
  if (!found.ok()) return found.status();
  std::vector<Version> out;
  for (const auto& [id, x] : found.value()->versions) out.push_back(x);
  return out;
}

std::string ReferenceModel::Dump() const {
  std::string out;
  for (const auto& [ext, s] : state_.subjects) {
    out += "subject " + ext + " created_tx " + std::to_string(s.created_tx) + " records " +
           std::to_string(s.record_count) + " versions " + std::to_string(s.version_count) + "\n";
    for (const auto& [rid, r] : s.records) {
      out += " record " + std::to_string(rid) + " retention_until " +
             std::to_string(r.retention_until) + " policy_class " +
             std::to_string(r.policy_class) + "\n";
      for (const auto& [vid, v] : r.versions) out += "  " + FormatVersion(v) + "\n";
    }
  }
  for (const auto& [vid, v] : state_.closed_log) out += "closed " + FormatVersion(v) + "\n";
  return out;
}

}  // namespace forgetlsm
