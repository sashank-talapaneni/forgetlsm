// In-memory reference model of the bitemporal semantics (spec sections 2-4, D18).
//
// The oracle the RocksDB store is tested against: no keys, no encryption, no
// erasure, no retention logic (retention_until and policy_class are only stored).
// Subjects are identified by external ID. All state lives in ordinary std::maps.
//
// Conventions (spec D2-D4, docs/decisions.md ADR-5):
//   - Intervals are half-open. Open valid end = kOpenValidEnd, open tx end = kOpenTxEnd.
//   - A version matches (v, k) when valid_start <= v < valid_end and tx_start <= k < tx_end.
//   - version_id = (tx_start << 8) | ordinal; ordinals follow the write order of the
//     section 4 algorithm; record_id = version_id of the record's first version.
//   - "Believed now" means tx_end == kOpenTxEnd.
//   - Lists are sorted by version_id ascending.
//   - A failed operation draws no transaction time and changes nothing.
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "engine/clock.h"
#include "engine/status.h"

namespace forgetlsm {

constexpr int kMaxVersionsPerCommit = 255;  // ordinals 0..254 (spec section 2)

struct Version {
  std::uint64_t record_id = 0;
  std::uint64_t version_id = 0;
  Day valid_start = 0;
  Day valid_end = kOpenValidEnd;
  TxTime tx_start = 0;
  TxTime tx_end = kOpenTxEnd;
  std::string payload;

  friend bool operator==(const Version& a, const Version& b) {
    return a.record_id == b.record_id && a.version_id == b.version_id &&
           a.valid_start == b.valid_start && a.valid_end == b.valid_end &&
           a.tx_start == b.tx_start && a.tx_end == b.tx_end && a.payload == b.payload;
  }
  friend bool operator!=(const Version& a, const Version& b) { return !(a == b); }
};

// True when x matches the bitemporal query (v, k).
inline bool Matches(const Version& x, Day v, TxTime k) {
  return x.valid_start <= v && v < x.valid_end && x.tx_start <= k && k < x.tx_end;
}

constexpr std::uint64_t MakeVersionId(TxTime tx_start, int ordinal) {
  return (static_cast<std::uint64_t>(tx_start) << 8) | static_cast<std::uint64_t>(ordinal);
}

// "9.2 | valid 2027-01-01..open | tx 1798761600000000..open | id ..." for messages and tests.
std::string FormatVersion(const Version& v);

struct ModelOptions {
  // Test-only lower limit for the per-commit version check (ADR-5 item 3); 1..255.
  int max_versions_per_commit = kMaxVersionsPerCommit;
};

class ReferenceModel {
 public:
  struct Record {
    std::uint64_t record_id = 0;
    Day retention_until = 0;
    std::uint8_t policy_class = 0;
    std::map<std::uint64_t, Version> versions;  // by version_id
  };
  struct Subject {
    std::string external_id;
    TxTime created_tx = 0;
    std::uint64_t record_count = 0;
    std::uint64_t version_count = 0;  // mirrors the S entry (I4)
    std::map<std::uint64_t, Record> records;  // by record_id
  };
  struct State {
    std::map<std::string, Subject> subjects;  // by external ID
    // Every version as it was when its transaction interval was closed (I2 check).
    std::map<std::uint64_t, Version> closed_log;  // by version_id
  };

  ReferenceModel(const Clock& clock, TxTimeSource& tx, ModelOptions options = {});

  // Creates the subject if new, then a record with one version
  // valid [valid_from, open), transaction [T, open). Returns record_id.
  // Errors: INVALID_INTERVAL (valid_from == open end), ERROR (external ID not 1-64 bytes).
  Result<std::uint64_t> insert_record(const std::string& external_id, Day valid_from,
                                      const std::string& payload, Day retention_until,
                                      std::uint8_t policy_class);

  // Spec section 4. Returns the new version ids in ordinal order.
  // Errors: NOT_FOUND, INVALID_INTERVAL (valid_from >= valid_to), TOO_MANY_VERSIONS.
  Result<std::vector<std::uint64_t>> correct(const std::string& external_id,
                                             std::uint64_t record_id, Day valid_from,
                                             Day valid_to, const std::string& payload);

  // Believed now, valid interval contains the Clock's today. NOT_FOUND if none.
  Result<Version> read_current(const std::string& external_id, std::uint64_t record_id) const;
  // Believed now, valid interval contains v. NOT_FOUND if none.
  Result<Version> read_valid_at(const std::string& external_id, std::uint64_t record_id,
                                Day v) const;
  // Every version with tx_start <= k < tx_end.
  Result<std::vector<Version>> read_known_at(const std::string& external_id,
                                             std::uint64_t record_id, TxTime k) const;
  // Every version matching (v, k).
  Result<std::vector<Version>> read_bitemporal(const std::string& external_id,
                                               std::uint64_t record_id, Day v, TxTime k) const;
  // Every version of the record.
  Result<std::vector<Version>> history(const std::string& external_id,
                                       std::uint64_t record_id) const;

  const State& state() const { return state_; }
  // Only for tests that check the invariant checker detects corruption.
  State& mutable_state_for_test() { return state_; }
  // Deterministic text dump of the whole state (determinism tests).
  std::string Dump() const;

 private:
  Result<const Record*> FindRecord(const std::string& external_id, std::uint64_t record_id) const;

  const Clock& clock_;
  TxTimeSource& tx_;
  ModelOptions options_;
  State state_;
};

}  // namespace forgetlsm
