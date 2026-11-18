#include "engine/value_codec.h"

#include <cstring>
#include <type_traits>

namespace forgetlsm::values {

namespace {

constexpr std::size_t kMaxExternalId = 64;  // ADR-2 item 3

template <typename T>
void PutLE(std::string* out, T value) {
  using U = std::make_unsigned_t<T>;
  U u = static_cast<U>(value);
  for (std::size_t i = 0; i < sizeof(T); ++i) out->push_back(static_cast<char>((u >> (8 * i)) & 0xFF));
}

template <typename T>
T GetLE(std::string_view b, std::size_t pos) {
  using U = std::make_unsigned_t<T>;
  U u = 0;
  for (std::size_t i = 0; i < sizeof(T); ++i) {
    u |= static_cast<U>(static_cast<U>(static_cast<std::uint8_t>(b[pos + i])) << (8 * i));
  }
  return static_cast<T>(u);
}

}  // namespace

std::string Encode(const VersionValue& v) {
  std::string out;
  out.reserve(kVersionValueFixedSize + v.sealed.ciphertext.size());
  out.push_back(static_cast<char>(v.sealed.enc));
  out.push_back(static_cast<char>(v.policy_class));
  PutLE<std::int32_t>(&out, v.valid_start);
  PutLE<std::int32_t>(&out, v.valid_end);
  PutLE<std::int64_t>(&out, v.tx_start);
  PutLE<std::int64_t>(&out, v.tx_end);
  out.append(reinterpret_cast<const char*>(v.sealed.nonce.data()), kNonceSize);
  out.append(v.sealed.ciphertext);
  out.append(reinterpret_cast<const char*>(v.sealed.tag.data()), kTagSize);
  return out;
}

Result<VersionValue> DecodeVersionValue(std::string_view b) {
  if (b.size() < kVersionValueFixedSize) {
    return Status::Error("version value too short: " + std::to_string(b.size()) + " bytes");
  }
  VersionValue v;
  v.sealed.enc = static_cast<std::uint8_t>(b[0]);
  if (v.sealed.enc > 1) return Status::Error("version value: enc must be 0 or 1");
  v.policy_class = static_cast<std::uint8_t>(b[1]);
  v.valid_start = GetLE<std::int32_t>(b, 2);
  v.valid_end = GetLE<std::int32_t>(b, 6);
  v.tx_start = GetLE<std::int64_t>(b, 10);
  v.tx_end = GetLE<std::int64_t>(b, 18);
  std::memcpy(v.sealed.nonce.data(), b.data() + 26, kNonceSize);
  const std::size_t ct_len = b.size() - kVersionValueFixedSize;
  v.sealed.ciphertext.assign(b.data() + 26 + kNonceSize, ct_len);
  std::memcpy(v.sealed.tag.data(), b.data() + 26 + kNonceSize + ct_len, kTagSize);
  return v;
}

Result<std::string> Encode(const SubjectValue& s) {
  if (s.external_id.empty() || s.external_id.size() > kMaxExternalId) {
    return Status::Error("S value: external ID must be 1 to 64 bytes");
  }
  std::string out = s.external_id;
  PutLE<std::int64_t>(&out, s.created_tx);
  PutLE<std::uint64_t>(&out, s.record_count);
  PutLE<std::uint64_t>(&out, s.version_count);
  return out;
}

Result<SubjectValue> DecodeSubjectValue(std::string_view b) {
  if (b.size() < kSubjectValueFixedSize + 1 || b.size() > kSubjectValueFixedSize + kMaxExternalId) {
    return Status::Error("S value has " + std::to_string(b.size()) + " bytes, want 25 to 88");
  }
  const std::size_t n = b.size() - kSubjectValueFixedSize;
  SubjectValue s;
  s.external_id.assign(b.data(), n);
  s.created_tx = GetLE<std::int64_t>(b, n);
  s.record_count = GetLE<std::uint64_t>(b, n + 8);
  s.version_count = GetLE<std::uint64_t>(b, n + 16);
  return s;
}

std::string Encode(const RetentionValue& r) {
  std::string out;
  PutLE<std::int32_t>(&out, r.retention_until);
  out.push_back(static_cast<char>(r.policy_class));
  return out;
}

Result<RetentionValue> DecodeRetentionValue(std::string_view b) {
  if (b.size() != kRetentionValueSize) {
    return Status::Error("R value has " + std::to_string(b.size()) + " bytes, want 5");
  }
  RetentionValue r;
  r.retention_until = GetLE<std::int32_t>(b, 0);
  r.policy_class = static_cast<std::uint8_t>(b[4]);
  return r;
}

const char* HoldScopeName(HoldScope s) {
  switch (s) {
    case HoldScope::kSubject: return "SUBJECT";
    case HoldScope::kRecord: return "RECORD";
  }
  return "?";
}

const char* RequestStateName(RequestState s) {
  switch (s) {
    case RequestState::kRequested: return "REQUESTED";
    case RequestState::kPostponed: return "POSTPONED";
    case RequestState::kAuthorized: return "AUTHORIZED";
    case RequestState::kAccessBlocked: return "ACCESS_BLOCKED";
    case RequestState::kKeyRemoved: return "KEY_REMOVED";
    case RequestState::kCleanupPending: return "CLEANUP_PENDING";
    case RequestState::kCompleted: return "COMPLETED";
  }
  return "?";
}

std::string Encode(const HoldValue& h) {
  std::string out;
  out.push_back(static_cast<char>(h.scope));
  PutLE<std::uint64_t>(&out, h.record_id);
  PutLE<std::int64_t>(&out, h.placed_at);
  PutLE<std::int64_t>(&out, h.released_at);
  return out;
}

Result<HoldValue> DecodeHoldValue(std::string_view b) {
  if (b.size() != kHoldValueSize) {
    return Status::Error("H value has " + std::to_string(b.size()) + " bytes, want 25");
  }
  const auto scope = static_cast<std::uint8_t>(b[0]);
  if (scope > 1) return Status::Error("H value: scope " + std::to_string(scope) + " is not 0 or 1");
  HoldValue h;
  h.scope = static_cast<HoldScope>(scope);
  h.record_id = GetLE<std::uint64_t>(b, 1);
  h.placed_at = GetLE<std::int64_t>(b, 9);
  h.released_at = GetLE<std::int64_t>(b, 17);
  return h;
}

std::string Encode(const BlockedValue& x) {
  std::string out;
  PutLE<std::int64_t>(&out, x.request_id);
  out.push_back(static_cast<char>(x.state));
  return out;
}

Result<BlockedValue> DecodeBlockedValue(std::string_view b) {
  if (b.size() != kBlockedValueSize) {
    return Status::Error("X value has " + std::to_string(b.size()) + " bytes, want 9");
  }
  const auto state = static_cast<std::uint8_t>(b[8]);
  if (state < 1 || state > 7) return Status::Error("X value: state " + std::to_string(state) + " is not 1..7");
  BlockedValue x;
  x.request_id = GetLE<std::int64_t>(b, 0);
  x.state = static_cast<RequestState>(state);
  return x;
}

}  // namespace forgetlsm::values
