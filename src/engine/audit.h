// Audit log (spec section 8, D16; ADR-15).
//
// Append-only JSON lines in <log_dir>/log/audit.jsonl; the checkpoint (seq, hash) in
// <log_dir>/checkpoint/checkpoint, rewritten after every append (tmp, fsync, rename,
// fsync dir). Every line:
//   {"seq":N,"real_time":us,"event_type":"NAME","request_id":id,"token":"hex32",
//    "details":{...canonical...},"prev_hash":"hex64","hash":"hex64"}
// hash = SHA-256(prev_hash || seq u64 LE || real_time i64 LE || type code u8 ||
//                request_id i64 LE || token 16 || len(details) u32 LE || details).
// The first prev_hash is 32 zero bytes. The log never holds payloads, external IDs or
// record_ids; the only identifier is the token.
#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "engine/json.h"
#include "engine/keys.h"
#include "engine/status.h"

namespace forgetlsm {

enum class EventType : std::uint8_t {
  kErasureRequested = 1,
  kErasurePostponed = 2,
  kErasureAuthorized = 3,
  kAccessBlocked = 4,
  kKeyRemoved = 5,
  kKeyRemovalSkipped = 6,
  kTombstoned = 7,
  kCleanupQueued = 8,
  kCleanupStarted = 9,
  kCleanupCheckFailed = 10,
  kDeadlineMissed = 11,
  kCleanupCompleted = 12,
  kHoldPlaced = 13,
  kHoldReleased = 14,
  kRetentionChanged = 15,
  kErasureCancelled = 16,  // ADR-15: cancel (ADR-11) is an action too
};
const char* EventTypeName(EventType t);
bool EventTypeFromName(const std::string& name, EventType* out);

using Hash = std::array<std::uint8_t, 32>;
std::string HashHex(const Hash& h);

struct AuditEvent {
  std::uint64_t seq = 0;
  std::int64_t real_time = 0;
  EventType type = EventType::kErasureRequested;
  std::int64_t request_id = 0;
  keys::Token token{};
  json::Value details = json::Value::MakeObject({});
  Hash prev_hash{};
  Hash hash{};
};

// Canonical bytes of spec section 8 (without prev_hash) and the chained hash.
std::string CanonicalEventBytes(const AuditEvent& e);
Hash ChainHash(const Hash& prev, const AuditEvent& e);
std::string EventLine(const AuditEvent& e);  // one JSON line, no trailing newline

enum class VerifyOutcome { kOk, kHashMismatch, kChainBreak, kSeqGap, kCheckpointMismatch, kMalformed };
const char* VerifyOutcomeName(VerifyOutcome o);

struct VerifyResult {
  VerifyOutcome outcome = VerifyOutcome::kOk;
  std::uint64_t seq = 0;     // first bad seq (0 when OK)
  std::uint64_t events = 0;  // events read
  std::string detail;
  bool ok() const { return outcome == VerifyOutcome::kOk; }
  std::string ToString() const;  // "OK events=12" or "CHAIN_BREAK seq=4 (...)"
};

// Paths inside a log directory.
std::string AuditLogPath(const std::string& log_dir);
std::string AuditCheckpointPath(const std::string& log_dir);

// Recomputes the chain from the first event; compares with the stored values and with
// the checkpoint. Read-only.
VerifyResult VerifyLog(const std::string& log_dir);

class AuditLog {
 public:
  // Opens (creating the directories) and reads the existing log to continue the chain.
  static Result<std::unique_ptr<AuditLog>> Open(const std::string& log_dir);
  // Appends one event: line + fsync, then the checkpoint. Thread-safe.
  Status Append(std::int64_t real_time, EventType type, std::int64_t request_id, const keys::Token& token,
                json::Value::Object details);
  // Event types already in the log for a request (recovery, spec section 8 crash rule).
  std::set<EventType> TypesFor(std::int64_t request_id) const;
  VerifyResult Verify() const;
  std::uint64_t last_seq() const;
  const std::string& dir() const { return dir_; }

 private:
  explicit AuditLog(std::string dir) : dir_(std::move(dir)) {}
  std::string dir_;
  mutable std::mutex mu_;  // leaf lock
  std::uint64_t seq_ = 0;
  Hash last_{};
  std::map<std::int64_t, std::set<EventType>> types_;
  int fd_ = -1;

 public:
  ~AuditLog();
};

// Details helpers.
json::Value JInt(std::int64_t v);
json::Value JStr(const std::string& s);

}  // namespace forgetlsm
