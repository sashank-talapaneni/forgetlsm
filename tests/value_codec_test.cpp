// Value encoding (spec section 2, ADR-6 item 1) and the plaintext payload codec.
#include "engine/value_codec.h"

#include <gtest/gtest.h>

#include <string>

#include "engine/payload_codec.h"

namespace forgetlsm::values {
namespace {

VersionValue Sample(std::string payload) {
  VersionValue v;
  v.policy_class = 1;
  v.valid_start = -5;
  v.valid_end = kOpenValidEnd;
  v.tx_start = 1798761600000000;
  v.tx_end = kOpenTxEnd;
  v.sealed.enc = 0;
  v.sealed.ciphertext = std::move(payload);
  return v;
}

TEST(VersionValue, RoundTripEmptySmallAnd256BytePayloads) {
  for (std::string p : {std::string(), std::string("9.2"), std::string(256, '\xAB')}) {
    VersionValue v = Sample(p);
    std::string bytes = Encode(v);
    EXPECT_EQ(bytes.size(), kVersionValueFixedSize + p.size());
    auto back = DecodeVersionValue(bytes);
    ASSERT_TRUE(back.ok()) << back.status().ToString();
    EXPECT_EQ(back.value(), v);
  }
}

TEST(VersionValue, RoundTripEncryptedFields) {
  VersionValue v = Sample("ciphertext");
  v.sealed.enc = 1;
  for (std::size_t i = 0; i < kNonceSize; ++i) v.sealed.nonce[i] = static_cast<std::uint8_t>(i + 1);
  for (std::size_t i = 0; i < kTagSize; ++i) v.sealed.tag[i] = static_cast<std::uint8_t>(0xF0 + i);
  auto back = DecodeVersionValue(Encode(v));
  ASSERT_TRUE(back.ok());
  EXPECT_EQ(back.value(), v);
}

TEST(VersionValue, ExactByteLayoutIsLittleEndianInSpecOrder) {
  VersionValue v;
  v.sealed.enc = 1;
  v.policy_class = 2;
  v.valid_start = 0x01020304;
  v.valid_end = -2;  // 0xFFFFFFFE
  v.tx_start = 0x0102030405060708;
  v.tx_end = kOpenTxEnd;
  v.sealed.nonce.fill(0xAA);
  v.sealed.ciphertext = "xy";
  v.sealed.tag.fill(0xBB);
  std::string b = Encode(v);
  std::string want;
  want += '\x01';                                     // enc
  want += '\x02';                                     // policy_class
  want += std::string("\x04\x03\x02\x01", 4);         // valid_start
  want += std::string("\xFE\xFF\xFF\xFF", 4);         // valid_end
  want += std::string("\x08\x07\x06\x05\x04\x03\x02\x01", 8);  // tx_start
  want += std::string("\xFF\xFF\xFF\xFF\xFF\xFF\xFF\x7F", 8);  // tx_end = INT64_MAX
  want += std::string(12, '\xAA');                    // nonce
  want += "xy";                                       // ciphertext
  want += std::string(16, '\xBB');                    // tag
  EXPECT_EQ(b, want);
}

TEST(VersionValue, RejectsMalformed) {
  std::string good = Encode(Sample("abc"));
  EXPECT_FALSE(DecodeVersionValue("").ok());
  EXPECT_FALSE(DecodeVersionValue(good.substr(0, kVersionValueFixedSize - 1)).ok());  // too short
  std::string bad_enc = good;
  bad_enc[0] = 2;
  EXPECT_FALSE(DecodeVersionValue(bad_enc).ok());
  // Exactly 54 bytes is a valid value with an empty payload.
  auto empty = DecodeVersionValue(Encode(Sample("")));
  ASSERT_TRUE(empty.ok());
  EXPECT_EQ(empty.value().sealed.ciphertext, "");
}

TEST(SubjectValue, RoundTrip) {
  for (std::string ext : {std::string("S"), std::string("S000001"), std::string(64, 'x')}) {
    SubjectValue s{ext, 1798761600000000, 3, 17};
    auto bytes = Encode(s);
    ASSERT_TRUE(bytes.ok());
    EXPECT_EQ(bytes.value().size(), ext.size() + 24);
    auto back = DecodeSubjectValue(bytes.value());
    ASSERT_TRUE(back.ok()) << back.status().ToString();
    EXPECT_EQ(back.value(), s);
  }
}

TEST(SubjectValue, ExactByteLayout) {
  SubjectValue s{"AB", 0x0102030405060708, 1, 0x0200};
  std::string want = "AB";
  want += std::string("\x08\x07\x06\x05\x04\x03\x02\x01", 8);
  want += std::string("\x01\0\0\0\0\0\0\0", 8);
  want += std::string("\0\x02\0\0\0\0\0\0", 8);
  EXPECT_EQ(Encode(s).value(), want);
}

TEST(SubjectValue, RejectsBadExternalIdAndSizes) {
  EXPECT_FALSE(Encode(SubjectValue{"", 0, 0, 0}).ok());
  EXPECT_FALSE(Encode(SubjectValue{std::string(65, 'x'), 0, 0, 0}).ok());
  EXPECT_FALSE(DecodeSubjectValue(std::string(24, '\0')).ok());   // empty external_id
  EXPECT_FALSE(DecodeSubjectValue(std::string(23, '\0')).ok());   // too short
  EXPECT_FALSE(DecodeSubjectValue(std::string(89, 'x')).ok());    // 65-byte external_id
  EXPECT_TRUE(DecodeSubjectValue(std::string(88, 'x')).ok());     // 64-byte external_id
}

TEST(RetentionValue, RoundTripAndLayout) {
  RetentionValue r{20999, 1};
  std::string b = Encode(r);
  EXPECT_EQ(b, std::string("\x07\x52\0\0\x01", 5));  // 20999 = 0x5207
  auto back = DecodeRetentionValue(b);
  ASSERT_TRUE(back.ok());
  EXPECT_EQ(back.value(), r);
  RetentionValue neg{-1, 0};
  EXPECT_EQ(DecodeRetentionValue(Encode(neg)).value(), neg);
}

TEST(RetentionValue, RejectsWrongSize) {
  EXPECT_FALSE(DecodeRetentionValue("").ok());
  EXPECT_FALSE(DecodeRetentionValue(std::string(4, '\0')).ok());
  EXPECT_FALSE(DecodeRetentionValue(std::string(6, '\0')).ok());
}

TEST(PlaintextCodec, SealsAsEncZeroWithZeroNonceAndTag) {
  PlaintextCodec codec;
  keys::Token token{};
  token[0] = 7;
  for (std::string p : {std::string(), std::string("9.2"), std::string(256, 'z')}) {
    auto sealed = codec.Seal(token, 1, 2, p);
    ASSERT_TRUE(sealed.ok());
    EXPECT_EQ(sealed.value().enc, 0);
    EXPECT_EQ(sealed.value().ciphertext, p);
    for (auto b : sealed.value().nonce) EXPECT_EQ(b, 0);
    for (auto b : sealed.value().tag) EXPECT_EQ(b, 0);
    auto opened = codec.Open(token, 1, 2, sealed.value());
    ASSERT_TRUE(opened.ok());
    EXPECT_EQ(opened.value(), p);
  }
}

TEST(PlaintextCodec, RefusesEncryptedValues) {
  PlaintextCodec codec;
  SealedPayload s;
  s.enc = 1;
  EXPECT_FALSE(codec.Open(keys::Token{}, 1, 2, s).ok());
}

// ---- H and X values (ADR-10 item 2) ----

TEST(ValueCodec, HoldValueRoundTripAndBytes) {
  using forgetlsm::kOpenTxEnd;
  HoldValue h{HoldScope::kRecord, 0x0102030405060708ULL, 1804636800000000, kOpenTxEnd};
  const std::string b = Encode(h);
  ASSERT_EQ(b.size(), 25u);
  EXPECT_EQ(static_cast<std::uint8_t>(b[0]), 1);
  EXPECT_EQ(static_cast<std::uint8_t>(b[1]), 0x08);  // little-endian record_id
  auto d = DecodeHoldValue(b);
  ASSERT_TRUE(d.ok());
  EXPECT_EQ(d.value(), h);
  EXPECT_TRUE(d.value().active());
  HoldValue released = h;
  released.released_at = 1804636800000001;
  EXPECT_FALSE(DecodeHoldValue(Encode(released)).value().active());
  EXPECT_FALSE(DecodeHoldValue(b.substr(0, 24)).ok());
  EXPECT_FALSE(DecodeHoldValue(b + "x").ok());
  std::string bad = b;
  bad[0] = 2;
  EXPECT_FALSE(DecodeHoldValue(bad).ok());
}

TEST(ValueCodec, BlockedValueRoundTripAndBytes) {
  BlockedValue x{1804636800000005, RequestState::kAccessBlocked};
  const std::string b = Encode(x);
  ASSERT_EQ(b.size(), 9u);
  EXPECT_EQ(static_cast<std::uint8_t>(b[8]), 4);
  auto d = DecodeBlockedValue(b);
  ASSERT_TRUE(d.ok());
  EXPECT_EQ(d.value(), x);
  for (int state : {0, 8, 255}) {
    std::string bad = b;
    bad[8] = static_cast<char>(state);
    EXPECT_FALSE(DecodeBlockedValue(bad).ok()) << state;
  }
  EXPECT_FALSE(DecodeBlockedValue(b.substr(0, 8)).ok());
  EXPECT_STREQ(RequestStateName(RequestState::kCompleted), "COMPLETED");
  EXPECT_STREQ(HoldScopeName(HoldScope::kSubject), "SUBJECT");
}

// Q value (ADR-11 item 1): 108-byte head + 22 bytes per blocker, little-endian.
RequestValue SampleRequest() {
  RequestValue q;
  for (std::size_t i = 0; i < q.token.size(); ++i) q.token[i] = static_cast<std::uint8_t>(0xA0 + i);
  q.state = RequestState::kPostponed;
  q.stop_after_block = true;
  q.requested_at = 1804636800000001;
  q.postponed_at = 1804636800000002;
  q.updated_at = 1804636800000009;
  q.deadline = 1700000000123456;
  q.attempt = 3;
  q.recheck_day = 20999;
  q.last_error = 1;
  q.blockers.push_back({0, 1804636800000000ull << 8, 20999, 0, 0});
  q.blockers.push_back({1, 0, 0, 1804636800000005, 0});
  q.blockers.push_back({1, 77, 0, 1804636800000006, 1});
  return q;
}

TEST(ValueCodec, RequestValueRoundTripAndBytes) {
  const RequestValue q = SampleRequest();
  const std::string b = Encode(q);
  ASSERT_EQ(b.size(), kRequestValueFixedSize + 3 * kRequestBlockerSize);
  EXPECT_EQ(kRequestValueFixedSize, 108u);
  EXPECT_EQ(kRequestBlockerSize, 22u);
  EXPECT_EQ(static_cast<std::uint8_t>(b[0]), 0xA0);
  EXPECT_EQ(static_cast<std::uint8_t>(b[16]), 2) << "state POSTPONED";
  EXPECT_EQ(static_cast<std::uint8_t>(b[17]), 1) << "flags: bit0 stop_after_block";
  EXPECT_EQ(static_cast<std::uint8_t>(b[18]), 0x01) << "requested_at little-endian";
  // Not reached = INT64_MIN: authorized_at (offset 34) is 00..00 80.
  EXPECT_EQ(static_cast<std::uint8_t>(b[34]), 0x00);
  EXPECT_EQ(static_cast<std::uint8_t>(b[41]), 0x80);
  EXPECT_EQ(static_cast<std::uint8_t>(b[98]), 3) << "attempt";
  EXPECT_EQ(static_cast<std::uint8_t>(b[102]), 0x03) << "reason_code = RETENTION | HOLD, from the blockers";
  EXPECT_EQ(static_cast<std::uint8_t>(b[107]), 1) << "last_error";
  auto d = DecodeRequestValue(b);
  ASSERT_TRUE(d.ok()) << d.status().ToString();
  EXPECT_EQ(d.value(), q);
  EXPECT_EQ(d.value().reason_code(), 3);

  RequestValue empty;
  empty.state = RequestState::kRequested;
  EXPECT_EQ(Encode(empty).size(), 108u);
  EXPECT_EQ(DecodeRequestValue(Encode(empty)).value(), empty);
  EXPECT_EQ(empty.recheck_day, kOpenValidEnd) << "recheck_day none = INT32_MAX";
  EXPECT_EQ(empty.authorized_at, kNoTxTime) << "not reached = INT64_MIN";
}

TEST(ValueCodec, RequestValueRejectsBadBytes) {
  const std::string b = Encode(SampleRequest());
  EXPECT_FALSE(DecodeRequestValue(b.substr(0, 107)).ok());
  EXPECT_FALSE(DecodeRequestValue(b + "x").ok()) << "size must be 108 + 22N";
  for (int state : {0, 9, 255}) {
    std::string bad = b;
    bad[16] = static_cast<char>(state);
    EXPECT_FALSE(DecodeRequestValue(bad).ok()) << state;
  }
  std::string cancelled = b;
  cancelled[16] = 8;
  ASSERT_TRUE(DecodeRequestValue(cancelled).ok()) << "8 = CANCELLED is a Q state (ADR-11 item 2)";
  EXPECT_EQ(DecodeRequestValue(cancelled).value().state, RequestState::kCancelled);
  std::string flags = b;
  flags[17] = 4;
  EXPECT_FALSE(DecodeRequestValue(flags).ok()) << "unknown flag bit";
  std::string reason = b;
  reason[102] = 1;
  EXPECT_FALSE(DecodeRequestValue(reason).ok()) << "reason_code must match the blocker list";
  std::string kind = b;
  kind[108] = 2;
  EXPECT_FALSE(DecodeRequestValue(kind).ok()) << "blocker kind 0 or 1";
  std::string scope = b;
  scope[108 + 22 + 21] = 2;
  EXPECT_FALSE(DecodeRequestValue(scope).ok()) << "blocker scope 0 or 1";
  std::string err = b;
  err[107] = 2;
  EXPECT_FALSE(DecodeRequestValue(err).ok()) << "last_error 0 or 1";
  EXPECT_STREQ(RequestStateName(RequestState::kCancelled), "CANCELLED");
}

TEST(ValueCodec, ErasedMarkerHasExactlyTheFourD11Fields) {
  ErasedMarkerValue m;
  m.token.fill(0x5A);
  m.request_id = 1804636800000003;
  m.erased_at = 1804636800000007;
  m.versions_erased = 42;
  const std::string b = Encode(m);
  ASSERT_EQ(b.size(), 40u) << "token 16 + request_id 8 + erased_at 8 + versions_erased 8";
  EXPECT_EQ(static_cast<std::uint8_t>(b[0]), 0x5A);
  EXPECT_EQ(static_cast<std::uint8_t>(b[32]), 42);
  EXPECT_EQ(DecodeErasedMarkerValue(b).value(), m);
  EXPECT_FALSE(DecodeErasedMarkerValue(b.substr(0, 39)).ok());
  EXPECT_FALSE(DecodeErasedMarkerValue(b + "x").ok());
}

}  // namespace
}  // namespace forgetlsm::values
