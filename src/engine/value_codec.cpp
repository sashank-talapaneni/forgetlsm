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
    case RequestState::kCancelled: return "CANCELLED";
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

std::uint8_t RequestValue::reason_code() const {
  std::uint8_t c = 0;
  for (const RequestBlocker& b : blockers) c |= (b.kind == 0 ? 1 : 2);
  return c;
}

bool operator==(const RequestValue& a, const RequestValue& b) {
  return a.token == b.token && a.state == b.state && a.stop_after_block == b.stop_after_block &&
         a.needs_attention == b.needs_attention && a.requested_at == b.requested_at &&
         a.postponed_at == b.postponed_at && a.authorized_at == b.authorized_at &&
         a.blocked_at == b.blocked_at && a.key_removed_at == b.key_removed_at &&
         a.tombstoned_at == b.tombstoned_at && a.completed_at == b.completed_at &&
         a.cancelled_at == b.cancelled_at && a.updated_at == b.updated_at && a.deadline == b.deadline &&
         a.attempt == b.attempt && a.recheck_day == b.recheck_day && a.last_error == b.last_error &&
         a.blockers == b.blockers;
}

std::string Encode(const RequestValue& q) {
  std::string out;
  out.reserve(kRequestValueFixedSize + q.blockers.size() * kRequestBlockerSize);
  out.append(reinterpret_cast<const char*>(q.token.data()), q.token.size());
  out.push_back(static_cast<char>(q.state));
  out.push_back(static_cast<char>((q.stop_after_block ? 1 : 0) | (q.needs_attention ? 2 : 0)));
  for (TxTime t : {q.requested_at, q.postponed_at, q.authorized_at, q.blocked_at, q.key_removed_at,
                   q.tombstoned_at, q.completed_at, q.cancelled_at, q.updated_at}) {
    PutLE<std::int64_t>(&out, t);
  }
  PutLE<std::int64_t>(&out, q.deadline);
  PutLE<std::uint32_t>(&out, q.attempt);
  out.push_back(static_cast<char>(q.reason_code()));
  PutLE<std::int32_t>(&out, q.recheck_day);
  out.push_back(static_cast<char>(q.last_error));
  for (const RequestBlocker& b : q.blockers) {
    out.push_back(static_cast<char>(b.kind));
    PutLE<std::uint64_t>(&out, b.record_id);
    PutLE<std::int32_t>(&out, b.retention_until);
    PutLE<std::int64_t>(&out, b.hold_id);
    out.push_back(static_cast<char>(b.scope));
  }
  return out;
}

Result<RequestValue> DecodeRequestValue(std::string_view b) {
  if (b.size() < kRequestValueFixedSize || (b.size() - kRequestValueFixedSize) % kRequestBlockerSize != 0) {
    return Status::Error("Q value has " + std::to_string(b.size()) + " bytes, want 108 + 22N");
  }
  RequestValue q;
  std::memcpy(q.token.data(), b.data(), q.token.size());
  const auto state = static_cast<std::uint8_t>(b[16]);
  if (state < 1 || state > 8) return Status::Error("Q value: state " + std::to_string(state) + " is not 1..8");
  q.state = static_cast<RequestState>(state);
  const auto flags = static_cast<std::uint8_t>(b[17]);
  if (flags & ~3u) return Status::Error("Q value: unknown flag bits " + std::to_string(flags));
  q.stop_after_block = flags & 1;
  q.needs_attention = flags & 2;
  TxTime* ts[] = {&q.requested_at, &q.postponed_at, &q.authorized_at, &q.blocked_at, &q.key_removed_at,
                  &q.tombstoned_at, &q.completed_at, &q.cancelled_at, &q.updated_at};
  std::size_t pos = 18;
  for (TxTime* t : ts) {
    *t = GetLE<std::int64_t>(b, pos);
    pos += 8;
  }
  q.deadline = GetLE<std::int64_t>(b, 90);
  q.attempt = GetLE<std::uint32_t>(b, 98);
  const auto reason = static_cast<std::uint8_t>(b[102]);
  q.recheck_day = GetLE<std::int32_t>(b, 103);
  q.last_error = static_cast<std::uint8_t>(b[107]);
  if (q.last_error > 1) return Status::Error("Q value: last_error " + std::to_string(q.last_error) + " is not 0 or 1");
  for (pos = kRequestValueFixedSize; pos < b.size(); pos += kRequestBlockerSize) {
    RequestBlocker r;
    r.kind = static_cast<std::uint8_t>(b[pos]);
    r.record_id = GetLE<std::uint64_t>(b, pos + 1);
    r.retention_until = GetLE<std::int32_t>(b, pos + 9);
    r.hold_id = GetLE<std::int64_t>(b, pos + 13);
    r.scope = static_cast<std::uint8_t>(b[pos + 21]);
    if (r.kind > 1) return Status::Error("Q value: blocker kind " + std::to_string(r.kind) + " is not 0 or 1");
    if (r.scope > 1) return Status::Error("Q value: blocker scope " + std::to_string(r.scope) + " is not 0 or 1");
    q.blockers.push_back(r);
  }
  if (reason != q.reason_code()) {
    return Status::Error("Q value: reason_code " + std::to_string(reason) + " does not match the blockers");
  }
  return q;
}

std::string Encode(const ErasedMarkerValue& m) {
  std::string out(reinterpret_cast<const char*>(m.token.data()), m.token.size());
  PutLE<std::int64_t>(&out, m.request_id);
  PutLE<std::int64_t>(&out, m.erased_at);
  PutLE<std::uint64_t>(&out, m.versions_erased);
  return out;
}

Result<ErasedMarkerValue> DecodeErasedMarkerValue(std::string_view b) {
  if (b.size() != kErasedMarkerValueSize) {
    return Status::Error("M value has " + std::to_string(b.size()) + " bytes, want 40");
  }
  ErasedMarkerValue m;
  std::memcpy(m.token.data(), b.data(), m.token.size());
  m.request_id = GetLE<std::int64_t>(b, 16);
  m.erased_at = GetLE<std::int64_t>(b, 24);
  m.versions_erased = GetLE<std::uint64_t>(b, 32);
  return m;
}

}  // namespace forgetlsm::values
