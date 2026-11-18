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

}  // namespace
}  // namespace forgetlsm::values
