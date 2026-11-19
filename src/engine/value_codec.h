// Value encoding for the column families (spec section 2, docs/decisions.md ADR-6).
// Integers are little-endian; variable-length parts take their length from the value
// size (no length bytes).
//
//   versions  enc u8 | policy_class u8 | valid_start i32 | valid_end i32 |
//             tx_start i64 | tx_end i64 | nonce 12 | ciphertext (size - 54) | tag 16
//   S         external_id (size - 24, 1..64 bytes) | created_tx i64 |
//             record_count u64 | version_count u64
//   R         retention_until i32 | policy_class u8                        (5 bytes)
//   V         empty
//   H         scope u8 | record_id u64 | placed_at i64 | released_at i64  (25 bytes, ADR-10)
//   X         request_id u64 | state u8                                   (9 bytes, ADR-10)
//   Q         token 16 | state u8 | flags u8 | requested_at, postponed_at, authorized_at,
//             blocked_at, key_removed_at, tombstoned_at, completed_at, cancelled_at,
//             updated_at i64 | deadline i64 | attempt u32 | reason_code u8 |
//             recheck_day i32 | last_error u8          (108 bytes, ADR-11 item 1)
//             then per blocker: kind u8 | record_id u64 | retention_until i32 |
//             hold_id i64 | scope u8                   (22 bytes each)
//   M         token 16 | request_id i64 | erased_at i64 | versions_erased u64  (40 bytes, ADR-13)
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "engine/clock.h"
#include "engine/status.h"

namespace forgetlsm::values {

constexpr std::size_t kNonceSize = 12;
constexpr std::size_t kTagSize = 16;
constexpr std::size_t kVersionValueFixedSize = 1 + 1 + 4 + 4 + 8 + 8 + kNonceSize + kTagSize;  // 54
constexpr std::size_t kSubjectValueFixedSize = 8 + 8 + 8;                                     // 24
constexpr std::size_t kRetentionValueSize = 4 + 1;                                            // 5
constexpr std::size_t kHoldValueSize = 1 + 8 + 8 + 8;                                         // 25
constexpr std::size_t kBlockedValueSize = 8 + 1;                                              // 9
constexpr std::size_t kRequestValueFixedSize = 16 + 1 + 1 + 9 * 8 + 8 + 4 + 1 + 4 + 1;           // 108
constexpr std::size_t kRequestBlockerSize = 1 + 8 + 4 + 8 + 1;                                // 22
constexpr std::size_t kErasedMarkerValueSize = 16 + 8 + 8 + 8;                                // 40

// Hold scope (spec section 2 H entry; codes ADR-10).
enum class HoldScope : std::uint8_t { kSubject = 0, kRecord = 1 };
const char* HoldScopeName(HoldScope s);  // "SUBJECT", "RECORD"

// Erasure request states (spec section 6; codes ADR-10).
enum class RequestState : std::uint8_t {
  kRequested = 1,
  kPostponed = 2,
  kAuthorized = 3,
  kAccessBlocked = 4,
  kKeyRemoved = 5,
  kCleanupPending = 6,
  kCompleted = 7,
  kCancelled = 8,  // Q only, never in an X entry (ADR-11 item 2)
};
const char* RequestStateName(RequestState s);  // "REQUESTED", ...

// The payload as stored: enc = 0 means plaintext in `ciphertext` with zero nonce and tag.
struct SealedPayload {
  std::uint8_t enc = 0;
  std::array<std::uint8_t, kNonceSize> nonce{};
  std::string ciphertext;
  std::array<std::uint8_t, kTagSize> tag{};
  friend bool operator==(const SealedPayload& a, const SealedPayload& b) {
    return a.enc == b.enc && a.nonce == b.nonce && a.ciphertext == b.ciphertext && a.tag == b.tag;
  }
};

struct VersionValue {
  std::uint8_t policy_class = 0;
  Day valid_start = 0;
  Day valid_end = kOpenValidEnd;
  TxTime tx_start = 0;
  TxTime tx_end = kOpenTxEnd;
  SealedPayload sealed;  // enc, nonce, ciphertext, tag
  friend bool operator==(const VersionValue& a, const VersionValue& b) {
    return a.policy_class == b.policy_class && a.valid_start == b.valid_start &&
           a.valid_end == b.valid_end && a.tx_start == b.tx_start && a.tx_end == b.tx_end &&
           a.sealed == b.sealed;
  }
};

struct SubjectValue {
  std::string external_id;
  TxTime created_tx = 0;
  std::uint64_t record_count = 0;
  std::uint64_t version_count = 0;
  friend bool operator==(const SubjectValue& a, const SubjectValue& b) {
    return a.external_id == b.external_id && a.created_tx == b.created_tx &&
           a.record_count == b.record_count && a.version_count == b.version_count;
  }
};

struct RetentionValue {
  Day retention_until = 0;
  std::uint8_t policy_class = 0;
  friend bool operator==(const RetentionValue& a, const RetentionValue& b) {
    return a.retention_until == b.retention_until && a.policy_class == b.policy_class;
  }
};

std::string Encode(const VersionValue& v);
Result<VersionValue> DecodeVersionValue(std::string_view bytes);  // size >= 54, enc 0 or 1

Result<std::string> Encode(const SubjectValue& s);  // external_id must be 1..64 bytes
Result<SubjectValue> DecodeSubjectValue(std::string_view bytes);

std::string Encode(const RetentionValue& r);
Result<RetentionValue> DecodeRetentionValue(std::string_view bytes);  // exactly 5 bytes

// H entry. released_at = kOpenTxEnd while the hold is active.
struct HoldValue {
  HoldScope scope = HoldScope::kSubject;
  std::uint64_t record_id = 0;  // 0 for SUBJECT scope
  TxTime placed_at = 0;
  TxTime released_at = kOpenTxEnd;
  bool active() const { return released_at == kOpenTxEnd; }
  friend bool operator==(const HoldValue& a, const HoldValue& b) {
    return a.scope == b.scope && a.record_id == b.record_id && a.placed_at == b.placed_at &&
           a.released_at == b.released_at;
  }
};
std::string Encode(const HoldValue& h);
Result<HoldValue> DecodeHoldValue(std::string_view bytes);  // exactly 25 bytes, scope 0 or 1

// X entry: written when ACCESS_BLOCKED is reached, kept permanently (spec section 2).
struct BlockedValue {
  std::int64_t request_id = 0;
  RequestState state = RequestState::kAccessBlocked;
  friend bool operator==(const BlockedValue& a, const BlockedValue& b) {
    return a.request_id == b.request_id && a.state == b.state;
  }
};
std::string Encode(const BlockedValue& x);
Result<BlockedValue> DecodeBlockedValue(std::string_view bytes);  // exactly 9 bytes, state 1..7

// M entry, the erased marker (D11): exactly four fields, no intervals, record ids or
// external ID. erased_at = T of the step 5 commit.
struct ErasedMarkerValue {
  std::array<std::uint8_t, 16> token{};
  std::int64_t request_id = 0;
  TxTime erased_at = 0;
  std::uint64_t versions_erased = 0;
  friend bool operator==(const ErasedMarkerValue& a, const ErasedMarkerValue& b) {
    return a.token == b.token && a.request_id == b.request_id && a.erased_at == b.erased_at &&
           a.versions_erased == b.versions_erased;
  }
};
std::string Encode(const ErasedMarkerValue& m);
Result<ErasedMarkerValue> DecodeErasedMarkerValue(std::string_view bytes);  // exactly 40 bytes

// One stored postponement blocker (spec section 5): kind 0 RETENTION_ACTIVE (record_id,
// retention_until), kind 1 HOLD_ACTIVE (hold_id, scope, record_id = held record or 0).
struct RequestBlocker {
  std::uint8_t kind = 0;
  std::uint64_t record_id = 0;
  Day retention_until = 0;
  std::int64_t hold_id = 0;
  std::uint8_t scope = 0;
  friend bool operator==(const RequestBlocker& a, const RequestBlocker& b) {
    return a.kind == b.kind && a.record_id == b.record_id && a.retention_until == b.retention_until &&
           a.hold_id == b.hold_id && a.scope == b.scope;
  }
};

// Q entry: one erasure request (spec sections 2 and 6, ADR-11 item 1). Timestamps are
// transaction times T of the commit that first entered the state, kNoTxTime if not
// reached; updated_at is the T of the latest Q write. deadline is REAL time (D13), not a
// transaction time. recheck_day kOpenValidEnd = none.
struct RequestValue {
  std::array<std::uint8_t, 16> token{};
  RequestState state = RequestState::kRequested;
  bool stop_after_block = false;  // flags bit0 (ADR-1)
  bool needs_attention = false;   // flags bit1 (spec section 6 step 7)
  TxTime requested_at = kNoTxTime;
  TxTime postponed_at = kNoTxTime;
  TxTime authorized_at = kNoTxTime;
  TxTime blocked_at = kNoTxTime;
  TxTime key_removed_at = kNoTxTime;
  TxTime tombstoned_at = kNoTxTime;
  TxTime completed_at = kNoTxTime;
  TxTime cancelled_at = kNoTxTime;
  TxTime updated_at = kNoTxTime;
  std::int64_t deadline = 0;  // real-time microseconds; 0 until authorized
  std::uint32_t attempt = 0;
  Day recheck_day = kOpenValidEnd;
  std::uint8_t last_error = 0;  // 0 none, 1 IO_ERROR
  std::vector<RequestBlocker> blockers;
  // Stored reason_code: bit0 if any RETENTION_ACTIVE blocker, bit1 if any HOLD_ACTIVE.
  std::uint8_t reason_code() const;
  friend bool operator==(const RequestValue& a, const RequestValue& b);
};
std::string Encode(const RequestValue& q);
// Size 108 + 22N, state 1..8, known flag bits, reason_code consistent with the blockers.
Result<RequestValue> DecodeRequestValue(std::string_view bytes);

}  // namespace forgetlsm::values
