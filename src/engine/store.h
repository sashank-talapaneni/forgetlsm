// The bitemporal store on RocksDB (spec sections 2-4). Same behaviour as the
// ReferenceModel (model.h), checked by the differential test (T1).
//
// Every write is one WriteBatch with one transaction time from the injected
// TxTimeSource (D3). Reads take a RocksDB snapshot so they see one consistent state.
// Conventions as in the model: ADR-5 (ordinals, empty results, failed operations draw
// no transaction time), ADR-6 (value bytes).
//
// Not yet: per-subject locks (Prompt 4), erasure and retention checks (P3), encryption
// (Prompt 8, through PayloadCodec).
#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "engine/bitemporal.h"
#include "engine/clock.h"
#include "engine/db.h"
#include "engine/keys.h"
#include "engine/payload_codec.h"
#include "engine/status.h"
#include "engine/value_codec.h"

namespace forgetlsm {

struct StoreOptions {
  // Test-only lower limit for the per-commit version check (ADR-5 item 3); clamped to 1..255.
  int max_versions_per_commit = kMaxVersionsPerCommit;
};

class Store {
 public:
  // Opens (or creates) the database at `path`. `clock` gives today for read_current;
  // `tx` gives commit times. Both must outlive the store. codec defaults to PlaintextCodec.
  static Result<std::unique_ptr<Store>> Open(const std::string& path, bool create_if_missing,
                                             const Clock& clock, TxTimeSource& tx,
                                             std::unique_ptr<PayloadCodec> codec = nullptr,
                                             StoreOptions options = {});
  Status Close();

  // ---- writes (spec section 3) ----
  Result<std::uint64_t> insert_record(const std::string& external_id, Day valid_from,
                                      const std::string& payload, Day retention_until,
                                      std::uint8_t policy_class);
  Result<std::vector<std::uint64_t>> correct(const std::string& external_id,
                                             std::uint64_t record_id, Day valid_from,
                                             Day valid_to, const std::string& payload);

  // ---- reads (spec section 3, ADR-5 item 2) ----
  Result<Version> read_current(const std::string& external_id, std::uint64_t record_id) const;
  Result<Version> read_valid_at(const std::string& external_id, std::uint64_t record_id,
                                Day v) const;
  Result<std::vector<Version>> read_known_at(const std::string& external_id,
                                             std::uint64_t record_id, TxTime k) const;
  Result<std::vector<Version>> read_bitemporal(const std::string& external_id,
                                               std::uint64_t record_id, Day v, TxTime k) const;
  Result<std::vector<Version>> history(const std::string& external_id,
                                       std::uint64_t record_id) const;

  // ---- inspection for tests and checkers (one snapshot) ----
  struct SubjectDump {
    std::string external_id;  // from the E key
    keys::Token token{};
    values::SubjectValue s;                                    // the S entry
    std::set<std::pair<std::uint64_t, std::uint64_t>> v_keys;  // (record_id, version_id) of V entries
    std::map<std::uint64_t, values::RetentionValue> retention;  // R entries by record_id
    std::map<std::uint64_t, std::vector<Version>> records;      // versions CF, by record_id
  };
  Result<std::vector<SubjectDump>> DumpAll() const;

  Db& db() { return *db_; }

 private:
  enum class Access { kRead, kWrite };

  Store() = default;

  // Phase P3 fills this in (erasure state: X entry -> ERASED / SUBJECT_ERASING).
  // Called at the start of every read and write, after the subject is resolved
  // (token is empty for an insert that creates a new subject). Returns OK for now.
  Status check_subject_state(const std::string& external_id,
                             const std::optional<keys::Token>& token, Access access) const;

  Result<keys::Token> ResolveSubject(const rocksdb::ReadOptions& ro,
                                     const std::string& external_id) const;
  struct StoredVersion {
    Version version;              // payload is plaintext
    values::VersionValue value;   // as stored (sealed payload)
  };
  // All versions of one record in version_id order; NOT_FOUND "unknown record" if none.
  Result<std::vector<StoredVersion>> ReadRecord(const rocksdb::ReadOptions& ro,
                                                const keys::Token& token,
                                                std::uint64_t record_id) const;
  // Resolves the subject and reads the record under one snapshot.
  Result<std::vector<Version>> ReadForQuery(const std::string& external_id,
                                            std::uint64_t record_id) const;
  Result<keys::Token> NewToken(const rocksdb::ReadOptions& ro) const;

  const Clock* clock_ = nullptr;
  TxTimeSource* tx_ = nullptr;
  std::unique_ptr<PayloadCodec> codec_;
  StoreOptions options_;
  std::unique_ptr<Db> db_;

  // TODO(Prompt 4, P2a): replace with per-subject locks and a commit mutex.
  // The only lock in the store; every write takes it for its whole duration.
  mutable std::mutex write_mu_;
};

}  // namespace forgetlsm
