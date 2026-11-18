// Byte encoding of every key in the four column families (spec section 2).
//
//   versions       token(16) | record_id(8) | version_id(8)                 32 bytes
//   subject_index  'E' | external_id (1..64 bytes, raw)                     2..65 bytes
//                  'S' | token(16)                                          17 bytes
//                  'V' | token(16) | record_id(8) | version_id(8)           33 bytes
//   policy_state   'R' | token(16) | record_id(8)                           25 bytes
//                  'H' | token(16) | hold_id(8)                             25 bytes
//                  'Q' | request_id(8)                                       9 bytes
//                  'X' | token(16)                                          17 bytes
//   audit_meta     'M' | token(16)                                          17 bytes
//
// Integers in keys are big-endian, so bytewise order equals numeric order.
// Every integer in a key (record_id, version_id, hold_id, request_id) must be
// in [0, INT64_MAX]; encoders reject anything else and decoders reject keys
// with the top bit set (docs/decisions.md ADR-2). No key contains valid time.
//
// Ranges are half-open [start, end). A range for "prefix" is
// [prefix, prefix followed by N x 0xFF) where N = (bytes after the prefix in
// that key type) + 1, so the end sorts after every possible key with that
// prefix (ADR-2).
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "engine/status.h"

namespace forgetlsm::keys {

constexpr std::size_t kTokenSize = 16;
constexpr std::size_t kMaxExternalIdSize = 64;
using Token = std::array<std::uint8_t, kTokenSize>;

// One-letter prefixes (spec section 2). The versions family has no prefix.
constexpr char kExternalPrefix = 'E';        // subject_index: external_id -> token
constexpr char kSubjectPrefix = 'S';         // subject_index: token -> counts
constexpr char kSubjectVersionPrefix = 'V';  // subject_index: one per version
constexpr char kRetentionPrefix = 'R';       // policy_state
constexpr char kHoldPrefix = 'H';            // policy_state
constexpr char kRequestPrefix = 'Q';         // policy_state
constexpr char kBlockedPrefix = 'X';         // policy_state
constexpr char kErasedMarkerPrefix = 'M';    // audit_meta

// Encoded sizes.
constexpr std::size_t kVersionKeySize = kTokenSize + 8 + 8;             // 32
constexpr std::size_t kSubjectKeySize = 1 + kTokenSize;                 // 17
constexpr std::size_t kSubjectVersionKeySize = 1 + kTokenSize + 8 + 8;  // 33
constexpr std::size_t kRetentionKeySize = 1 + kTokenSize + 8;           // 25
constexpr std::size_t kHoldKeySize = 1 + kTokenSize + 8;                // 25
constexpr std::size_t kRequestKeySize = 1 + 8;                          // 9
constexpr std::size_t kBlockedKeySize = 1 + kTokenSize;                 // 17
constexpr std::size_t kErasedMarkerKeySize = 1 + kTokenSize;            // 17

struct VersionKey {  // versions
  Token token{};
  std::uint64_t record_id = 0;
  std::uint64_t version_id = 0;
  friend bool operator==(const VersionKey& a, const VersionKey& b) { return a.token == b.token && a.record_id == b.record_id && a.version_id == b.version_id; }
  friend bool operator!=(const VersionKey& a, const VersionKey& b) { return !(a == b); }
};
struct ExternalKey {  // subject_index 'E'
  std::string external_id;
  friend bool operator==(const ExternalKey& a, const ExternalKey& b) { return a.external_id == b.external_id; }
  friend bool operator!=(const ExternalKey& a, const ExternalKey& b) { return !(a == b); }
};
struct SubjectKey {  // subject_index 'S'
  Token token{};
  friend bool operator==(const SubjectKey& a, const SubjectKey& b) { return a.token == b.token; }
  friend bool operator!=(const SubjectKey& a, const SubjectKey& b) { return !(a == b); }
};
struct SubjectVersionKey {  // subject_index 'V'
  Token token{};
  std::uint64_t record_id = 0;
  std::uint64_t version_id = 0;
  friend bool operator==(const SubjectVersionKey& a, const SubjectVersionKey& b) { return a.token == b.token && a.record_id == b.record_id && a.version_id == b.version_id; }
  friend bool operator!=(const SubjectVersionKey& a, const SubjectVersionKey& b) { return !(a == b); }
};
struct RetentionKey {  // policy_state 'R'
  Token token{};
  std::uint64_t record_id = 0;
  friend bool operator==(const RetentionKey& a, const RetentionKey& b) { return a.token == b.token && a.record_id == b.record_id; }
  friend bool operator!=(const RetentionKey& a, const RetentionKey& b) { return !(a == b); }
};
struct HoldKey {  // policy_state 'H'
  Token token{};
  std::int64_t hold_id = 0;
  friend bool operator==(const HoldKey& a, const HoldKey& b) { return a.token == b.token && a.hold_id == b.hold_id; }
  friend bool operator!=(const HoldKey& a, const HoldKey& b) { return !(a == b); }
};
struct RequestKey {  // policy_state 'Q'
  std::int64_t request_id = 0;
  friend bool operator==(const RequestKey& a, const RequestKey& b) { return a.request_id == b.request_id; }
  friend bool operator!=(const RequestKey& a, const RequestKey& b) { return !(a == b); }
};
struct BlockedKey {  // policy_state 'X'
  Token token{};
  friend bool operator==(const BlockedKey& a, const BlockedKey& b) { return a.token == b.token; }
  friend bool operator!=(const BlockedKey& a, const BlockedKey& b) { return !(a == b); }
};
struct ErasedMarkerKey {  // audit_meta 'M'
  Token token{};
  friend bool operator==(const ErasedMarkerKey& a, const ErasedMarkerKey& b) { return a.token == b.token; }
  friend bool operator!=(const ErasedMarkerKey& a, const ErasedMarkerKey& b) { return !(a == b); }
};

Result<std::string> Encode(const VersionKey& k);
Result<std::string> Encode(const ExternalKey& k);
Result<std::string> Encode(const SubjectKey& k);
Result<std::string> Encode(const SubjectVersionKey& k);
Result<std::string> Encode(const RetentionKey& k);
Result<std::string> Encode(const HoldKey& k);
Result<std::string> Encode(const RequestKey& k);
Result<std::string> Encode(const BlockedKey& k);
Result<std::string> Encode(const ErasedMarkerKey& k);

Result<VersionKey> DecodeVersionKey(std::string_view bytes);
Result<ExternalKey> DecodeExternalKey(std::string_view bytes);
Result<SubjectKey> DecodeSubjectKey(std::string_view bytes);
Result<SubjectVersionKey> DecodeSubjectVersionKey(std::string_view bytes);
Result<RetentionKey> DecodeRetentionKey(std::string_view bytes);
Result<HoldKey> DecodeHoldKey(std::string_view bytes);
Result<RequestKey> DecodeRequestKey(std::string_view bytes);
Result<BlockedKey> DecodeBlockedKey(std::string_view bytes);
Result<ErasedMarkerKey> DecodeErasedMarkerKey(std::string_view bytes);

// Half-open key range [start, end).
struct KeyRange {
  std::string start;
  std::string end;
  bool Contains(std::string_view key) const;  // bytewise comparison
  friend bool operator==(const KeyRange& a, const KeyRange& b) { return a.start == b.start && a.end == b.end; }
  friend bool operator!=(const KeyRange& a, const KeyRange& b) { return !(a == b); }
};

// Per-subject ranges used by reads, erasure (DeleteRange) and cleanup
// (CompactRange, file check).
KeyRange VersionRange(const Token& token);                 // versions: all of a subject
KeyRange SubjectVersionRange(const Token& token);          // subject_index 'V'
KeyRange SubjectRange(const Token& token);                 // subject_index 'S' (one key)
KeyRange RetentionRange(const Token& token);               // policy_state 'R'
KeyRange HoldRange(const Token& token);                    // policy_state 'H'
KeyRange BlockedRange(const Token& token);                 // policy_state 'X' (one key)
KeyRange ErasedMarkerRange(const Token& token);            // audit_meta 'M' (one key)

// Per-record ranges; fail if record_id > INT64_MAX.
Result<KeyRange> VersionRange(const Token& token, std::uint64_t record_id);
Result<KeyRange> SubjectVersionRange(const Token& token, std::uint64_t record_id);

// Whole-prefix ranges: every 'E' key (cleanup after a restart past step 5,
// spec D22) and every 'Q' key (recovery reads every request).
KeyRange AllExternalRange();
KeyRange AllRequestRange();

// Lower-case hex of a token (key-store file names, spec D9).
std::string TokenHex(const Token& token);

}  // namespace forgetlsm::keys
