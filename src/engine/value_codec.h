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
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "engine/clock.h"
#include "engine/status.h"

namespace forgetlsm::values {

constexpr std::size_t kNonceSize = 12;
constexpr std::size_t kTagSize = 16;
constexpr std::size_t kVersionValueFixedSize = 1 + 1 + 4 + 4 + 8 + 8 + kNonceSize + kTagSize;  // 54
constexpr std::size_t kSubjectValueFixedSize = 8 + 8 + 8;                                     // 24
constexpr std::size_t kRetentionValueSize = 4 + 1;                                            // 5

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

}  // namespace forgetlsm::values
