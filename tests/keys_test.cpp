// Tests for the key encoding of spec section 2 (and ADR-2 for the details the
// spec leaves open). Written before the implementation (CLAUDE.md rule 2).
#include "engine/keys.h"

#include <gtest/gtest.h>
#include <rocksdb/comparator.h>
#include <rocksdb/db.h>
#include <rocksdb/options.h>

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <limits>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <string>
#include <vector>

#include <unistd.h>

namespace fk = forgetlsm::keys;
using fk::Token;

namespace {

constexpr std::uint64_t kMaxId = static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());
constexpr std::int64_t kMaxId64 = std::numeric_limits<std::int64_t>::max();

// Edge values for integer fields, in ascending numeric order. Includes the
// int32 and uint32 boundaries so an accidental 32-bit encoding would show.
const std::vector<std::uint64_t> kEdgeIds = {
    0, 1, 2, 0x7F, 0x80, 0xFF, 0x100, 0xFFFF, 0x10000,
    static_cast<std::uint64_t>(std::numeric_limits<std::int32_t>::max()),
    static_cast<std::uint64_t>(std::numeric_limits<std::int32_t>::max()) + 1,
    0xFFFFFFFFull, 0x100000000ull,
    // A realistic version_id: tx_start for 2027-03-10 in microseconds, << 8, ordinal 3.
    (1804636800000000ull << 8) | 3,
    kMaxId - 1, kMaxId};

Token MakeToken(std::uint8_t fill) {
  Token t;
  t.fill(fill);
  return t;
}

Token SeqToken() {  // 00 01 02 ... 0F
  Token t;
  for (std::size_t i = 0; i < t.size(); ++i) t[i] = static_cast<std::uint8_t>(i);
  return t;
}

std::string Bytes(std::initializer_list<int> b) {
  std::string s;
  for (int x : b) s.push_back(static_cast<char>(x));
  return s;
}

std::string TokenBytes(const Token& t) { return std::string(t.begin(), t.end()); }

std::string Ff(std::size_t n) { return std::string(n, '\xFF'); }

// Every token edge case that could break prefix grouping: neighbours that
// differ only in the last byte, all-zero and all-0xFF tokens.
std::vector<Token> EdgeTokens() {
  std::vector<Token> v;
  v.push_back(MakeToken(0x00));
  v.push_back(MakeToken(0xFF));
  Token a = SeqToken();
  v.push_back(a);
  Token b = a;
  b[15] = 0x10;  // a + 1 in the last byte
  v.push_back(b);
  Token c = a;
  c[15] = 0xFF;
  v.push_back(c);
  Token d = a;
  d[14] = static_cast<std::uint8_t>(d[14] + 1);
  d[15] = 0x00;  // next after c
  v.push_back(d);
  Token e = MakeToken(0x00);
  e[15] = 0x01;
  v.push_back(e);
  Token f = MakeToken(0xFF);
  f[15] = 0xFE;
  v.push_back(f);
  return v;
}

template <typename R>
std::string Must(const R& r) {
  EXPECT_TRUE(r.ok()) << r.status().ToString();
  return r.ok() ? r.value() : std::string();
}

bool BytewiseLess(const std::string& a, const std::string& b) {
  return rocksdb::BytewiseComparator()->Compare(a, b) < 0;
}

}  // namespace

// ---------------------------------------------------------------------------
// Exact byte layout
// ---------------------------------------------------------------------------

TEST(KeysLayout, VersionKeyIsTokenThenBigEndianIds) {
  auto r = fk::Encode(fk::VersionKey{SeqToken(), 0x0102030405060708ull, 0x1112131415161718ull});
  ASSERT_TRUE(r.ok());
  EXPECT_EQ(r.value(), TokenBytes(SeqToken()) + Bytes({1, 2, 3, 4, 5, 6, 7, 8}) +
                           Bytes({0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18}));
  EXPECT_EQ(r.value().size(), fk::kVersionKeySize);
  EXPECT_EQ(fk::kVersionKeySize, 32u);
}

TEST(KeysLayout, ExternalKeyIsPrefixThenRawBytes) {
  auto r = fk::Encode(fk::ExternalKey{"S000001"});
  ASSERT_TRUE(r.ok());
  EXPECT_EQ(r.value(), std::string("ES000001"));
}

TEST(KeysLayout, SubjectKey) {
  EXPECT_EQ(Must(fk::Encode(fk::SubjectKey{SeqToken()})), "S" + TokenBytes(SeqToken()));
  EXPECT_EQ(fk::kSubjectKeySize, 17u);
}

TEST(KeysLayout, SubjectVersionKey) {
  EXPECT_EQ(Must(fk::Encode(fk::SubjectVersionKey{SeqToken(), 1, 2})),
            "V" + TokenBytes(SeqToken()) + Bytes({0, 0, 0, 0, 0, 0, 0, 1}) +
                Bytes({0, 0, 0, 0, 0, 0, 0, 2}));
  EXPECT_EQ(fk::kSubjectVersionKeySize, 33u);
}

TEST(KeysLayout, RetentionKey) {
  EXPECT_EQ(Must(fk::Encode(fk::RetentionKey{SeqToken(), 0x0A0B})),
            "R" + TokenBytes(SeqToken()) + Bytes({0, 0, 0, 0, 0, 0, 0x0A, 0x0B}));
  EXPECT_EQ(fk::kRetentionKeySize, 25u);
}

TEST(KeysLayout, HoldKey) {
  EXPECT_EQ(Must(fk::Encode(fk::HoldKey{SeqToken(), 0x0102})),
            "H" + TokenBytes(SeqToken()) + Bytes({0, 0, 0, 0, 0, 0, 1, 2}));
  EXPECT_EQ(fk::kHoldKeySize, 25u);
}

TEST(KeysLayout, RequestKeyHasNoToken) {
  EXPECT_EQ(Must(fk::Encode(fk::RequestKey{kMaxId64})),
            "Q" + Bytes({0x7F, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF}));
  EXPECT_EQ(fk::kRequestKeySize, 9u);
}

TEST(KeysLayout, BlockedAndErasedMarkerKeys) {
  EXPECT_EQ(Must(fk::Encode(fk::BlockedKey{SeqToken()})), "X" + TokenBytes(SeqToken()));
  EXPECT_EQ(Must(fk::Encode(fk::ErasedMarkerKey{SeqToken()})), "M" + TokenBytes(SeqToken()));
}

TEST(KeysLayout, TokenHexIsLowerCase32Chars) {
  EXPECT_EQ(fk::TokenHex(SeqToken()), "000102030405060708090a0b0c0d0e0f");
  EXPECT_EQ(fk::TokenHex(MakeToken(0xAB)), "abababababababababababababababab");
  EXPECT_EQ(fk::TokenHex(MakeToken(0xFF)), std::string(32, 'f'));
}

// ---------------------------------------------------------------------------
// Round trips over edge values
// ---------------------------------------------------------------------------

TEST(KeysRoundTrip, VersionAndSubjectVersion) {
  for (const Token& t : EdgeTokens())
    for (std::uint64_t rid : kEdgeIds)
      for (std::uint64_t vid : {std::uint64_t{0}, std::uint64_t{1}, kMaxId}) {
        fk::VersionKey k{t, rid, vid};
        auto d = fk::DecodeVersionKey(Must(fk::Encode(k)));
        ASSERT_TRUE(d.ok()) << d.status().ToString();
        EXPECT_EQ(d.value(), k);
        fk::SubjectVersionKey sv{t, rid, vid};
        auto d2 = fk::DecodeSubjectVersionKey(Must(fk::Encode(sv)));
        ASSERT_TRUE(d2.ok()) << d2.status().ToString();
        EXPECT_EQ(d2.value(), sv);
      }
}

TEST(KeysRoundTrip, RetentionHoldRequest) {
  for (const Token& t : EdgeTokens())
    for (std::uint64_t id : kEdgeIds) {
      fk::RetentionKey r{t, id};
      auto dr = fk::DecodeRetentionKey(Must(fk::Encode(r)));
      ASSERT_TRUE(dr.ok());
      EXPECT_EQ(dr.value(), r);
      fk::HoldKey h{t, static_cast<std::int64_t>(id)};
      auto dh = fk::DecodeHoldKey(Must(fk::Encode(h)));
      ASSERT_TRUE(dh.ok());
      EXPECT_EQ(dh.value(), h);
      fk::RequestKey q{static_cast<std::int64_t>(id)};
      auto dq = fk::DecodeRequestKey(Must(fk::Encode(q)));
      ASSERT_TRUE(dq.ok());
      EXPECT_EQ(dq.value(), q);
    }
}

TEST(KeysRoundTrip, TokenOnlyKeys) {
  for (const Token& t : EdgeTokens()) {
    auto ds = fk::DecodeSubjectKey(Must(fk::Encode(fk::SubjectKey{t})));
    ASSERT_TRUE(ds.ok());
    EXPECT_EQ(ds.value().token, t);
    auto dx = fk::DecodeBlockedKey(Must(fk::Encode(fk::BlockedKey{t})));
    ASSERT_TRUE(dx.ok());
    EXPECT_EQ(dx.value().token, t);
    auto dm = fk::DecodeErasedMarkerKey(Must(fk::Encode(fk::ErasedMarkerKey{t})));
    ASSERT_TRUE(dm.ok());
    EXPECT_EQ(dm.value().token, t);
  }
}

TEST(KeysRoundTrip, ExternalIdLengthsOneTo64AndBinaryBytes) {
  for (std::size_t n = 1; n <= fk::kMaxExternalIdSize; ++n) {
    std::string id(n, 'a');
    auto d = fk::DecodeExternalKey(Must(fk::Encode(fk::ExternalKey{id})));
    ASSERT_TRUE(d.ok());
    EXPECT_EQ(d.value().external_id, id);
  }
  std::string bin = Bytes({0x00, 0xFF, 0x45, 0x00});
  auto d = fk::DecodeExternalKey(Must(fk::Encode(fk::ExternalKey{bin})));
  ASSERT_TRUE(d.ok());
  EXPECT_EQ(d.value().external_id, bin);
}

TEST(KeysRoundTrip, RandomValues) {
  std::mt19937_64 rng(253255);
  std::uniform_int_distribution<std::uint64_t> id(0, kMaxId);
  for (int i = 0; i < 2000; ++i) {
    Token t;
    for (auto& b : t) b = static_cast<std::uint8_t>(rng());
    fk::VersionKey k{t, id(rng), id(rng)};
    auto d = fk::DecodeVersionKey(Must(fk::Encode(k)));
    ASSERT_TRUE(d.ok());
    EXPECT_EQ(d.value(), k);
    fk::HoldKey h{t, static_cast<std::int64_t>(id(rng))};
    auto dh = fk::DecodeHoldKey(Must(fk::Encode(h)));
    ASSERT_TRUE(dh.ok());
    EXPECT_EQ(dh.value(), h);
  }
}

// ---------------------------------------------------------------------------
// Rejections (ADR-2)
// ---------------------------------------------------------------------------

TEST(KeysReject, IdsAboveInt64MaxOrNegative) {
  const std::uint64_t big = kMaxId + 1;
  EXPECT_FALSE(fk::Encode(fk::VersionKey{SeqToken(), big, 0}).ok());
  EXPECT_FALSE(fk::Encode(fk::VersionKey{SeqToken(), 0, big}).ok());
  EXPECT_FALSE(fk::Encode(fk::VersionKey{SeqToken(), ~0ull, ~0ull}).ok());
  EXPECT_FALSE(fk::Encode(fk::SubjectVersionKey{SeqToken(), big, 0}).ok());
  EXPECT_FALSE(fk::Encode(fk::SubjectVersionKey{SeqToken(), 0, big}).ok());
  EXPECT_FALSE(fk::Encode(fk::RetentionKey{SeqToken(), big}).ok());
  EXPECT_FALSE(fk::Encode(fk::HoldKey{SeqToken(), -1}).ok());
  EXPECT_FALSE(fk::Encode(fk::HoldKey{SeqToken(), std::numeric_limits<std::int64_t>::min()}).ok());
  EXPECT_FALSE(fk::Encode(fk::RequestKey{-1}).ok());
  EXPECT_FALSE(fk::VersionRange(SeqToken(), big).ok());
  EXPECT_FALSE(fk::SubjectVersionRange(SeqToken(), big).ok());
  auto r = fk::Encode(fk::RequestKey{-5});
  EXPECT_EQ(r.status().code(), forgetlsm::Code::kError);
}

TEST(KeysReject, ExternalIdEmptyOrTooLong) {
  EXPECT_FALSE(fk::Encode(fk::ExternalKey{""}).ok());
  EXPECT_FALSE(fk::Encode(fk::ExternalKey{std::string(65, 'a')}).ok());
  EXPECT_TRUE(fk::Encode(fk::ExternalKey{std::string(64, 'a')}).ok());
}

TEST(KeysReject, DecodeWrongLength) {
  std::string v = Must(fk::Encode(fk::VersionKey{SeqToken(), 1, 2}));
  EXPECT_FALSE(fk::DecodeVersionKey(v.substr(0, 31)).ok());
  EXPECT_FALSE(fk::DecodeVersionKey(v + "x").ok());
  EXPECT_FALSE(fk::DecodeVersionKey("").ok());
  std::string s = Must(fk::Encode(fk::SubjectKey{SeqToken()}));
  EXPECT_FALSE(fk::DecodeSubjectKey(s.substr(0, 16)).ok());
  EXPECT_FALSE(fk::DecodeSubjectKey(s + "x").ok());
  std::string sv = Must(fk::Encode(fk::SubjectVersionKey{SeqToken(), 1, 2}));
  EXPECT_FALSE(fk::DecodeSubjectVersionKey(sv.substr(0, 32)).ok());
  std::string r = Must(fk::Encode(fk::RetentionKey{SeqToken(), 1}));
  EXPECT_FALSE(fk::DecodeRetentionKey(r.substr(0, 24)).ok());
  std::string h = Must(fk::Encode(fk::HoldKey{SeqToken(), 1}));
  EXPECT_FALSE(fk::DecodeHoldKey(h + "x").ok());
  std::string q = Must(fk::Encode(fk::RequestKey{1}));
  EXPECT_FALSE(fk::DecodeRequestKey(q.substr(0, 8)).ok());
  EXPECT_FALSE(fk::DecodeBlockedKey("X").ok());
  EXPECT_FALSE(fk::DecodeErasedMarkerKey("M").ok());
  EXPECT_FALSE(fk::DecodeExternalKey("E").ok());                              // empty id
  EXPECT_FALSE(fk::DecodeExternalKey("E" + std::string(65, 'a')).ok());       // 65-byte id
  EXPECT_TRUE(fk::DecodeExternalKey("E" + std::string(64, 'a')).ok());
}

TEST(KeysReject, DecodeWrongPrefix) {
  std::string s = Must(fk::Encode(fk::SubjectKey{SeqToken()}));
  std::string x = Must(fk::Encode(fk::BlockedKey{SeqToken()}));
  std::string m = Must(fk::Encode(fk::ErasedMarkerKey{SeqToken()}));
  EXPECT_FALSE(fk::DecodeSubjectKey(x).ok());
  EXPECT_FALSE(fk::DecodeBlockedKey(m).ok());
  EXPECT_FALSE(fk::DecodeErasedMarkerKey(s).ok());
  std::string r = Must(fk::Encode(fk::RetentionKey{SeqToken(), 1}));
  std::string h = Must(fk::Encode(fk::HoldKey{SeqToken(), 1}));
  EXPECT_FALSE(fk::DecodeRetentionKey(h).ok());
  EXPECT_FALSE(fk::DecodeHoldKey(r).ok());
  EXPECT_FALSE(fk::DecodeExternalKey("SS000001").ok());
  std::string q = Must(fk::Encode(fk::RequestKey{1}));
  q[0] = 'R';
  EXPECT_FALSE(fk::DecodeRequestKey(q).ok());
  std::string sv = Must(fk::Encode(fk::SubjectVersionKey{SeqToken(), 1, 2}));
  sv[0] = 'W';
  EXPECT_FALSE(fk::DecodeSubjectVersionKey(sv).ok());
}

TEST(KeysReject, DecodeTopBitSet) {
  std::string v = Must(fk::Encode(fk::VersionKey{SeqToken(), 1, 2}));
  std::string v1 = v;
  v1[16] = static_cast<char>(0x80);  // record_id top bit
  EXPECT_FALSE(fk::DecodeVersionKey(v1).ok());
  std::string v2 = v;
  v2[24] = static_cast<char>(0x80);  // version_id top bit
  EXPECT_FALSE(fk::DecodeVersionKey(v2).ok());
  std::string sv = Must(fk::Encode(fk::SubjectVersionKey{SeqToken(), 1, 2}));
  sv[25] = static_cast<char>(0xFF);
  EXPECT_FALSE(fk::DecodeSubjectVersionKey(sv).ok());
  std::string r = Must(fk::Encode(fk::RetentionKey{SeqToken(), 1}));
  r[17] = static_cast<char>(0x80);
  EXPECT_FALSE(fk::DecodeRetentionKey(r).ok());
  std::string h = Must(fk::Encode(fk::HoldKey{SeqToken(), 1}));
  h[17] = static_cast<char>(0x80);
  EXPECT_FALSE(fk::DecodeHoldKey(h).ok());
  std::string q = Must(fk::Encode(fk::RequestKey{1}));
  q[1] = static_cast<char>(0x80);
  EXPECT_FALSE(fk::DecodeRequestKey(q).ok());
}

// ---------------------------------------------------------------------------
// Ordering: bytewise order (RocksDB's default comparator) = logical order
// ---------------------------------------------------------------------------

TEST(KeysOrder, SingleIntegerKeysSortNumerically) {
  for (std::size_t i = 0; i + 1 < kEdgeIds.size(); ++i) {
    std::uint64_t a = kEdgeIds[i], b = kEdgeIds[i + 1];
    ASSERT_LT(a, b);
    auto sa = static_cast<std::int64_t>(a), sb = static_cast<std::int64_t>(b);
    EXPECT_TRUE(BytewiseLess(Must(fk::Encode(fk::RequestKey{sa})), Must(fk::Encode(fk::RequestKey{sb}))))
        << a << " vs " << b;
    EXPECT_TRUE(BytewiseLess(Must(fk::Encode(fk::HoldKey{SeqToken(), sa})),
                             Must(fk::Encode(fk::HoldKey{SeqToken(), sb}))));
    EXPECT_TRUE(BytewiseLess(Must(fk::Encode(fk::RetentionKey{SeqToken(), a})),
                             Must(fk::Encode(fk::RetentionKey{SeqToken(), b}))));
  }
}

TEST(KeysOrder, CompositeKeysSortByTokenThenRecordThenVersion) {
  // Build every combination, sort the logical tuples and the encoded bytes
  // independently, and require the two orders to agree.
  std::vector<Token> tokens = EdgeTokens();
  std::vector<std::uint64_t> ids = kEdgeIds;
  struct Row {
    Token t;
    std::uint64_t r, v;
    std::string vk, svk;
  };
  std::vector<Row> rows;
  for (const Token& t : tokens)
    for (std::uint64_t r : ids)
      for (std::uint64_t v : {std::uint64_t{0}, std::uint64_t{1}, std::uint64_t{256}, kMaxId})
        rows.push_back({t, r, v, Must(fk::Encode(fk::VersionKey{t, r, v})),
                        Must(fk::Encode(fk::SubjectVersionKey{t, r, v}))});
  auto logical = rows;
  std::sort(logical.begin(), logical.end(), [](const Row& a, const Row& b) {
    if (a.t != b.t) return a.t < b.t;  // std::array<uint8_t> compares unsigned, lexicographically
    if (a.r != b.r) return a.r < b.r;
    return a.v < b.v;
  });
  auto by_vk = rows;
  std::sort(by_vk.begin(), by_vk.end(), [](const Row& a, const Row& b) { return BytewiseLess(a.vk, b.vk); });
  auto by_svk = rows;
  std::sort(by_svk.begin(), by_svk.end(), [](const Row& a, const Row& b) { return BytewiseLess(a.svk, b.svk); });
  for (std::size_t i = 0; i < rows.size(); ++i) {
    EXPECT_EQ(by_vk[i].vk, logical[i].vk) << "versions order differs at " << i;
    EXPECT_EQ(by_svk[i].svk, logical[i].svk) << "V order differs at " << i;
  }
}

TEST(KeysOrder, HoldKeysSortByTokenThenHoldId) {
  std::vector<std::pair<std::pair<Token, std::uint64_t>, std::string>> rows;
  for (const Token& t : EdgeTokens())
    for (std::uint64_t h : kEdgeIds)
      rows.push_back({{t, h}, Must(fk::Encode(fk::HoldKey{t, static_cast<std::int64_t>(h)}))});
  auto logical = rows;
  std::sort(logical.begin(), logical.end(), [](auto& a, auto& b) { return a.first < b.first; });
  std::sort(rows.begin(), rows.end(), [](auto& a, auto& b) { return BytewiseLess(a.second, b.second); });
  for (std::size_t i = 0; i < rows.size(); ++i) EXPECT_EQ(rows[i].second, logical[i].second);
}

// ---------------------------------------------------------------------------
// Ranges (ADR-2: end = prefix followed by (rest of key + 1) x 0xFF)
// ---------------------------------------------------------------------------

TEST(KeysRange, ExactEndBytes) {
  Token t = SeqToken();
  std::string tb = TokenBytes(t);
  EXPECT_EQ(fk::VersionRange(t), (fk::KeyRange{tb, tb + Ff(17)}));
  EXPECT_EQ(fk::SubjectVersionRange(t), (fk::KeyRange{"V" + tb, "V" + tb + Ff(17)}));
  EXPECT_EQ(fk::SubjectRange(t), (fk::KeyRange{"S" + tb, "S" + tb + Ff(1)}));
  EXPECT_EQ(fk::RetentionRange(t), (fk::KeyRange{"R" + tb, "R" + tb + Ff(9)}));
  EXPECT_EQ(fk::HoldRange(t), (fk::KeyRange{"H" + tb, "H" + tb + Ff(9)}));
  EXPECT_EQ(fk::BlockedRange(t), (fk::KeyRange{"X" + tb, "X" + tb + Ff(1)}));
  EXPECT_EQ(fk::ErasedMarkerRange(t), (fk::KeyRange{"M" + tb, "M" + tb + Ff(1)}));
  std::string rid = Bytes({0, 0, 0, 0, 0, 0, 0, 7});
  auto vr = fk::VersionRange(t, 7);
  ASSERT_TRUE(vr.ok());
  EXPECT_EQ(vr.value(), (fk::KeyRange{tb + rid, tb + rid + Ff(9)}));
  auto svr = fk::SubjectVersionRange(t, 7);
  ASSERT_TRUE(svr.ok());
  EXPECT_EQ(svr.value(), (fk::KeyRange{"V" + tb + rid, "V" + tb + rid + Ff(9)}));
  EXPECT_EQ(fk::AllExternalRange(), (fk::KeyRange{"E", "E" + Ff(65)}));
  EXPECT_EQ(fk::AllRequestRange(), (fk::KeyRange{"Q", "Q" + Ff(9)}));
}

TEST(KeysRange, AllFfTokenStillCoveredIncludingMaximalKeys) {
  // The hardest case: token = FF..FF and the largest possible ids. The end
  // bound must still sort after the key.
  Token t = MakeToken(0xFF);
  std::string vk = Must(fk::Encode(fk::VersionKey{t, kMaxId, kMaxId}));
  EXPECT_TRUE(fk::VersionRange(t).Contains(vk));
  std::string sk = Must(fk::Encode(fk::SubjectKey{t}));
  EXPECT_TRUE(fk::SubjectRange(t).Contains(sk));
  // A key of the theoretical all-0xFF shape (not encodable) is also inside.
  EXPECT_TRUE(fk::VersionRange(t).Contains(TokenBytes(t) + Ff(16)));
  EXPECT_TRUE(fk::HoldRange(t).Contains("H" + TokenBytes(t) + Ff(8)));
  EXPECT_TRUE(fk::AllExternalRange().Contains("E" + Ff(64)));
}

TEST(KeysRange, ContainsIsHalfOpen) {
  fk::KeyRange r = fk::SubjectRange(SeqToken());
  EXPECT_TRUE(r.Contains(r.start));
  EXPECT_FALSE(r.Contains(r.end));
  EXPECT_FALSE(r.Contains("S"));
}

// ---------------------------------------------------------------------------
// Prefix scans: a token range groups all of that subject's keys and nothing else
// ---------------------------------------------------------------------------

namespace {

// All keys for one token in each column family, tagged by owner token.
struct Family {
  std::map<std::string, std::string, bool (*)(const std::string&, const std::string&)> keys{BytewiseLess};
  void Add(const std::string& key, const std::string& owner) { keys.emplace(key, owner); }
  // Keys in [range.start, range.end) in sorted order.
  std::vector<std::string> Scan(const fk::KeyRange& r) const {
    std::vector<std::string> out;
    for (auto it = keys.lower_bound(r.start); it != keys.end() && BytewiseLess(it->first, r.end); ++it)
      out.push_back(it->first);
    return out;
  }
};

struct Db {
  Family versions, subject_index, policy_state, audit_meta;
  // Expected keys per (owner, kind).
  std::map<std::string, std::set<std::string>> expected;
};

std::string Owner(const Token& t) { return fk::TokenHex(t); }

Db BuildDb() {
  Db db;
  std::vector<std::uint64_t> ids = {0, 1, 0xFF, kMaxId};
  int ext = 0;
  for (const Token& t : EdgeTokens()) {
    std::string o = Owner(t);
    for (std::uint64_t r : ids) {
      for (std::uint64_t v : ids) {
        std::string vk = Must(fk::Encode(fk::VersionKey{t, r, v}));
        db.versions.Add(vk, o);
        db.expected[o + "/versions"].insert(vk);
        db.expected[o + "/versions/" + std::to_string(r)].insert(vk);
        std::string svk = Must(fk::Encode(fk::SubjectVersionKey{t, r, v}));
        db.subject_index.Add(svk, o);
        db.expected[o + "/V"].insert(svk);
        db.expected[o + "/V/" + std::to_string(r)].insert(svk);
      }
      std::string rk = Must(fk::Encode(fk::RetentionKey{t, r}));
      db.policy_state.Add(rk, o);
      db.expected[o + "/R"].insert(rk);
      std::string hk = Must(fk::Encode(fk::HoldKey{t, static_cast<std::int64_t>(r)}));
      db.policy_state.Add(hk, o);
      db.expected[o + "/H"].insert(hk);
    }
    std::string sk = Must(fk::Encode(fk::SubjectKey{t}));
    db.subject_index.Add(sk, o);
    db.expected[o + "/S"].insert(sk);
    std::string xk = Must(fk::Encode(fk::BlockedKey{t}));
    db.policy_state.Add(xk, o);
    db.expected[o + "/X"].insert(xk);
    std::string mk = Must(fk::Encode(fk::ErasedMarkerKey{t}));
    db.audit_meta.Add(mk, o);
    db.expected[o + "/M"].insert(mk);
    // E keys chosen to collide with other prefixes if ranges were wrong:
    // an external id that starts with token-like bytes.
    std::string id = "S" + std::to_string(ext++) + std::string(t.begin(), t.begin() + 4);
    std::string ek = Must(fk::Encode(fk::ExternalKey{id}));
    db.subject_index.Add(ek, "ext");
    db.expected["E"].insert(ek);
  }
  for (std::uint64_t q : {std::uint64_t{0}, std::uint64_t{1}, std::uint64_t{0xFFFF}, kMaxId}) {
    std::string qk = Must(fk::Encode(fk::RequestKey{static_cast<std::int64_t>(q)}));
    db.policy_state.Add(qk, "req");
    db.expected["Q"].insert(qk);
  }
  db.subject_index.Add("E" + std::string(64, '\xFF'), "ext");  // largest possible E key
  db.expected["E"].insert("E" + std::string(64, '\xFF'));
  return db;
}

void ExpectScan(const Family& f, const fk::KeyRange& r, const std::set<std::string>& want,
                const std::string& what) {
  std::vector<std::string> got = f.Scan(r);
  std::set<std::string> got_set(got.begin(), got.end());
  EXPECT_EQ(got.size(), got_set.size()) << what;
  EXPECT_EQ(got_set, want) << what << ": got " << got.size() << " keys, want " << want.size();
}

}  // namespace

TEST(KeysPrefixScan, TokenRangesGroupExactlyThatSubject) {
  Db db = BuildDb();
  for (const Token& t : EdgeTokens()) {
    std::string o = Owner(t);
    ExpectScan(db.versions, fk::VersionRange(t), db.expected[o + "/versions"], o + " versions");
    ExpectScan(db.subject_index, fk::SubjectVersionRange(t), db.expected[o + "/V"], o + " V");
    ExpectScan(db.subject_index, fk::SubjectRange(t), db.expected[o + "/S"], o + " S");
    ExpectScan(db.policy_state, fk::RetentionRange(t), db.expected[o + "/R"], o + " R");
    ExpectScan(db.policy_state, fk::HoldRange(t), db.expected[o + "/H"], o + " H");
    ExpectScan(db.policy_state, fk::BlockedRange(t), db.expected[o + "/X"], o + " X");
    ExpectScan(db.audit_meta, fk::ErasedMarkerRange(t), db.expected[o + "/M"], o + " M");
  }
}

TEST(KeysPrefixScan, RecordRangesGroupExactlyThatRecord) {
  Db db = BuildDb();
  for (const Token& t : EdgeTokens())
    for (std::uint64_t r : {std::uint64_t{0}, std::uint64_t{1}, std::uint64_t{0xFF}, kMaxId}) {
      std::string o = Owner(t);
      auto vr = fk::VersionRange(t, r);
      ASSERT_TRUE(vr.ok());
      ExpectScan(db.versions, vr.value(), db.expected[o + "/versions/" + std::to_string(r)],
                 o + " versions record " + std::to_string(r));
      auto svr = fk::SubjectVersionRange(t, r);
      ASSERT_TRUE(svr.ok());
      ExpectScan(db.subject_index, svr.value(), db.expected[o + "/V/" + std::to_string(r)],
                 o + " V record " + std::to_string(r));
    }
}

TEST(KeysPrefixScan, WholePrefixRanges) {
  Db db = BuildDb();
  ExpectScan(db.subject_index, fk::AllExternalRange(), db.expected["E"], "all E");
  ExpectScan(db.policy_state, fk::AllRequestRange(), db.expected["Q"], "all Q");
}

TEST(KeysPrefixScan, RangesOfOneSubjectAreDisjointAcrossPrefixes) {
  Token t = SeqToken();
  std::vector<fk::KeyRange> si = {fk::SubjectVersionRange(t), fk::SubjectRange(t), fk::AllExternalRange()};
  std::vector<fk::KeyRange> ps = {fk::RetentionRange(t), fk::HoldRange(t), fk::BlockedRange(t),
                                  fk::AllRequestRange()};
  for (auto* group : {&si, &ps})
    for (std::size_t i = 0; i < group->size(); ++i)
      for (std::size_t j = i + 1; j < group->size(); ++j) {
        const auto& a = (*group)[i];
        const auto& b = (*group)[j];
        bool disjoint = !BytewiseLess(a.start, b.end) || !BytewiseLess(b.start, a.end);
        EXPECT_TRUE(disjoint) << i << " vs " << j;
      }
}

// The same prefix-scan property through a real RocksDB iterator with
// iterate_lower_bound / iterate_upper_bound, as later phases will use it.
TEST(KeysPrefixScan, RealRocksDbIteratorHonoursRanges) {
  namespace fs = std::filesystem;
  fs::path dir = fs::temp_directory_path() /
                 ("forgetlsm_keys_test_" + std::to_string(static_cast<long>(::getpid())));
  fs::remove_all(dir);
  rocksdb::Options opts;
  opts.create_if_missing = true;
  rocksdb::DB* raw = nullptr;
  ASSERT_TRUE(rocksdb::DB::Open(opts, dir.string(), &raw).ok());
  std::unique_ptr<rocksdb::DB> db(raw);
  Db model = BuildDb();
  for (const auto& kv : model.versions.keys) ASSERT_TRUE(db->Put({}, kv.first, kv.second).ok());
  ASSERT_TRUE(db->Flush({}).ok());  // half in an SST, half in the memtable
  // Add one more subject after the flush.
  Token extra = MakeToken(0x42);
  std::set<std::string> extra_keys;
  for (std::uint64_t r : {std::uint64_t{3}, kMaxId}) {
    std::string k = Must(fk::Encode(fk::VersionKey{extra, r, 9}));
    extra_keys.insert(k);
    ASSERT_TRUE(db->Put({}, k, "x").ok());
  }
  auto scan = [&](const fk::KeyRange& r) {
    rocksdb::ReadOptions ro;
    rocksdb::Slice lo(r.start), hi(r.end);
    ro.iterate_lower_bound = &lo;
    ro.iterate_upper_bound = &hi;
    std::unique_ptr<rocksdb::Iterator> it(db->NewIterator(ro));
    std::set<std::string> out;
    for (it->Seek(r.start); it->Valid(); it->Next()) out.insert(it->key().ToString());
    EXPECT_TRUE(it->status().ok());
    return out;
  };
  for (const Token& t : EdgeTokens())
    EXPECT_EQ(scan(fk::VersionRange(t)), model.expected[Owner(t) + "/versions"]) << Owner(t);
  EXPECT_EQ(scan(fk::VersionRange(extra)), extra_keys);
  db.reset();
  fs::remove_all(dir);
}
