#include "engine/keys.h"

#include <cstring>
#include <limits>

namespace forgetlsm::keys {
namespace {

constexpr std::uint64_t kMaxKeyInt = static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());

void PutBigEndian64(std::string* out, std::uint64_t v) {
  for (int shift = 56; shift >= 0; shift -= 8) out->push_back(static_cast<char>((v >> shift) & 0xFF));
}

std::uint64_t GetBigEndian64(std::string_view in, std::size_t pos) {
  std::uint64_t v = 0;
  for (std::size_t i = 0; i < 8; ++i) v = (v << 8) | static_cast<std::uint8_t>(in[pos + i]);
  return v;
}

void PutToken(std::string* out, const Token& t) { out->append(reinterpret_cast<const char*>(t.data()), t.size()); }

Token GetToken(std::string_view in, std::size_t pos) {
  Token t;
  std::memcpy(t.data(), in.data() + pos, kTokenSize);
  return t;
}

Status CheckId(std::uint64_t v, const char* field) {
  if (v > kMaxKeyInt) return Status::Error(std::string(field) + " out of key range [0, INT64_MAX]");
  return Status::Ok();
}

Status CheckId(std::int64_t v, const char* field) {
  if (v < 0) return Status::Error(std::string(field) + " is negative; keys hold [0, INT64_MAX]");
  return Status::Ok();
}

// Validates length and prefix (if any) before a decoder reads fields.
Status CheckShape(std::string_view in, std::size_t size, char prefix, const char* what) {
  if (in.size() != size)
    return Status::Error(std::string(what) + " key has " + std::to_string(in.size()) + " bytes, want " +
                         std::to_string(size));
  if (prefix != '\0' && in[0] != prefix) return Status::Error(std::string(what) + " key has wrong prefix");
  return Status::Ok();
}

// Reads a key integer at pos, rejecting a set top bit (ADR-2).
Status ReadId(std::string_view in, std::size_t pos, const char* field, std::uint64_t* out) {
  std::uint64_t v = GetBigEndian64(in, pos);
  if (v > kMaxKeyInt) return Status::Error(std::string(field) + " has the top bit set");
  *out = v;
  return Status::Ok();
}

// [prefix, prefix + (rest + 1) x 0xFF)
KeyRange RangeFor(std::string prefix, std::size_t rest) {
  KeyRange r;
  r.end = prefix + std::string(rest + 1, '\xFF');
  r.start = std::move(prefix);
  return r;
}

std::string Prefixed(char p, const Token& t) {
  std::string s(1, p);
  PutToken(&s, t);
  return s;
}

std::string TokenOnly(const Token& t) {
  std::string s;
  PutToken(&s, t);
  return s;
}

}  // namespace

// ---- Encoders ---------------------------------------------------------------

Result<std::string> Encode(const VersionKey& k) {
  if (Status s = CheckId(k.record_id, "record_id"); !s.ok()) return s;
  if (Status s = CheckId(k.version_id, "version_id"); !s.ok()) return s;
  std::string out;
  out.reserve(kVersionKeySize);
  PutToken(&out, k.token);
  PutBigEndian64(&out, k.record_id);
  PutBigEndian64(&out, k.version_id);
  return out;
}

Result<std::string> Encode(const ExternalKey& k) {
  if (k.external_id.empty()) return Status::Error("external_id is empty");
  if (k.external_id.size() > kMaxExternalIdSize) return Status::Error("external_id longer than 64 bytes");
  return std::string(1, kExternalPrefix) + k.external_id;
}

Result<std::string> Encode(const SubjectKey& k) { return Prefixed(kSubjectPrefix, k.token); }

Result<std::string> Encode(const SubjectVersionKey& k) {
  if (Status s = CheckId(k.record_id, "record_id"); !s.ok()) return s;
  if (Status s = CheckId(k.version_id, "version_id"); !s.ok()) return s;
  std::string out = Prefixed(kSubjectVersionPrefix, k.token);
  PutBigEndian64(&out, k.record_id);
  PutBigEndian64(&out, k.version_id);
  return out;
}

Result<std::string> Encode(const RetentionKey& k) {
  if (Status s = CheckId(k.record_id, "record_id"); !s.ok()) return s;
  std::string out = Prefixed(kRetentionPrefix, k.token);
  PutBigEndian64(&out, k.record_id);
  return out;
}

Result<std::string> Encode(const HoldKey& k) {
  if (Status s = CheckId(k.hold_id, "hold_id"); !s.ok()) return s;
  std::string out = Prefixed(kHoldPrefix, k.token);
  PutBigEndian64(&out, static_cast<std::uint64_t>(k.hold_id));
  return out;
}

Result<std::string> Encode(const RequestKey& k) {
  if (Status s = CheckId(k.request_id, "request_id"); !s.ok()) return s;
  std::string out(1, kRequestPrefix);
  PutBigEndian64(&out, static_cast<std::uint64_t>(k.request_id));
  return out;
}

Result<std::string> Encode(const BlockedKey& k) { return Prefixed(kBlockedPrefix, k.token); }

Result<std::string> Encode(const ErasedMarkerKey& k) { return Prefixed(kErasedMarkerPrefix, k.token); }

// ---- Decoders ---------------------------------------------------------------

Result<VersionKey> DecodeVersionKey(std::string_view in) {
  if (Status s = CheckShape(in, kVersionKeySize, '\0', "versions"); !s.ok()) return s;
  VersionKey k;
  k.token = GetToken(in, 0);
  if (Status s = ReadId(in, kTokenSize, "record_id", &k.record_id); !s.ok()) return s;
  if (Status s = ReadId(in, kTokenSize + 8, "version_id", &k.version_id); !s.ok()) return s;
  return k;
}

Result<ExternalKey> DecodeExternalKey(std::string_view in) {
  if (in.empty() || in[0] != kExternalPrefix) return Status::Error("E key has wrong prefix");
  if (in.size() < 2 || in.size() > 1 + kMaxExternalIdSize)
    return Status::Error("E key external_id must be 1..64 bytes");
  return ExternalKey{std::string(in.substr(1))};
}

Result<SubjectKey> DecodeSubjectKey(std::string_view in) {
  if (Status s = CheckShape(in, kSubjectKeySize, kSubjectPrefix, "S"); !s.ok()) return s;
  return SubjectKey{GetToken(in, 1)};
}

Result<SubjectVersionKey> DecodeSubjectVersionKey(std::string_view in) {
  if (Status s = CheckShape(in, kSubjectVersionKeySize, kSubjectVersionPrefix, "V"); !s.ok()) return s;
  SubjectVersionKey k;
  k.token = GetToken(in, 1);
  if (Status s = ReadId(in, 1 + kTokenSize, "record_id", &k.record_id); !s.ok()) return s;
  if (Status s = ReadId(in, 1 + kTokenSize + 8, "version_id", &k.version_id); !s.ok()) return s;
  return k;
}

Result<RetentionKey> DecodeRetentionKey(std::string_view in) {
  if (Status s = CheckShape(in, kRetentionKeySize, kRetentionPrefix, "R"); !s.ok()) return s;
  RetentionKey k;
  k.token = GetToken(in, 1);
  if (Status s = ReadId(in, 1 + kTokenSize, "record_id", &k.record_id); !s.ok()) return s;
  return k;
}

Result<HoldKey> DecodeHoldKey(std::string_view in) {
  if (Status s = CheckShape(in, kHoldKeySize, kHoldPrefix, "H"); !s.ok()) return s;
  HoldKey k;
  k.token = GetToken(in, 1);
  std::uint64_t id = 0;
  if (Status s = ReadId(in, 1 + kTokenSize, "hold_id", &id); !s.ok()) return s;
  k.hold_id = static_cast<std::int64_t>(id);
  return k;
}

Result<RequestKey> DecodeRequestKey(std::string_view in) {
  if (Status s = CheckShape(in, kRequestKeySize, kRequestPrefix, "Q"); !s.ok()) return s;
  std::uint64_t id = 0;
  if (Status s = ReadId(in, 1, "request_id", &id); !s.ok()) return s;
  return RequestKey{static_cast<std::int64_t>(id)};
}

Result<BlockedKey> DecodeBlockedKey(std::string_view in) {
  if (Status s = CheckShape(in, kBlockedKeySize, kBlockedPrefix, "X"); !s.ok()) return s;
  return BlockedKey{GetToken(in, 1)};
}

Result<ErasedMarkerKey> DecodeErasedMarkerKey(std::string_view in) {
  if (Status s = CheckShape(in, kErasedMarkerKeySize, kErasedMarkerPrefix, "M"); !s.ok()) return s;
  return ErasedMarkerKey{GetToken(in, 1)};
}

// ---- Ranges -----------------------------------------------------------------

bool KeyRange::Contains(std::string_view key) const {
  // std::string_view::compare is bytewise on unsigned char values (memcmp), as
  // RocksDB's default BytewiseComparator.
  return key.compare(start) >= 0 && key.compare(end) < 0;
}

KeyRange VersionRange(const Token& t) { return RangeFor(TokenOnly(t), 16); }
KeyRange SubjectVersionRange(const Token& t) { return RangeFor(Prefixed(kSubjectVersionPrefix, t), 16); }
KeyRange SubjectRange(const Token& t) { return RangeFor(Prefixed(kSubjectPrefix, t), 0); }
KeyRange RetentionRange(const Token& t) { return RangeFor(Prefixed(kRetentionPrefix, t), 8); }
KeyRange HoldRange(const Token& t) { return RangeFor(Prefixed(kHoldPrefix, t), 8); }
KeyRange BlockedRange(const Token& t) { return RangeFor(Prefixed(kBlockedPrefix, t), 0); }
KeyRange ErasedMarkerRange(const Token& t) { return RangeFor(Prefixed(kErasedMarkerPrefix, t), 0); }

Result<KeyRange> VersionRange(const Token& t, std::uint64_t record_id) {
  if (Status s = CheckId(record_id, "record_id"); !s.ok()) return s;
  std::string p = TokenOnly(t);
  PutBigEndian64(&p, record_id);
  return RangeFor(std::move(p), 8);
}

Result<KeyRange> SubjectVersionRange(const Token& t, std::uint64_t record_id) {
  if (Status s = CheckId(record_id, "record_id"); !s.ok()) return s;
  std::string p = Prefixed(kSubjectVersionPrefix, t);
  PutBigEndian64(&p, record_id);
  return RangeFor(std::move(p), 8);
}

KeyRange AllExternalRange() { return RangeFor(std::string(1, kExternalPrefix), kMaxExternalIdSize); }
KeyRange AllRequestRange() { return RangeFor(std::string(1, kRequestPrefix), 8); }

std::string TokenHex(const Token& t) {
  static const char kHex[] = "0123456789abcdef";
  std::string s;
  s.reserve(2 * kTokenSize);
  for (std::uint8_t b : t) {
    s.push_back(kHex[b >> 4]);
    s.push_back(kHex[b & 0xF]);
  }
  return s;
}

}  // namespace forgetlsm::keys
