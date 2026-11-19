// Key Manager, AES-256-GCM codec and the encrypted store (P4a, Prompt 8; spec D6-D9;
// ADR-12). T10's key-file checks are here at the KeyManager level; T10 after step 4 is in
// tests/erasure_keys_test.cpp.
#include <gtest/gtest.h>
#include <rocksdb/db.h>
#include <sys/stat.h>
#include <unistd.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <string>

#include "engine/aes_gcm_codec.h"
#include "engine/key_manager.h"
#include "engine/opgen.h"
#include "engine/store.h"
#include "store_driver.h"
#include "test_util.h"

namespace forgetlsm {
namespace {

using testing::TempDir;

keys::Token Tok(std::uint8_t b) {
  keys::Token t{};
  t.fill(b);
  return t;
}

std::string ReadFile(const std::string& path) {
  std::ifstream f(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(f), {});
}

TEST(KeyManager, CreateWritesOne32ByteFileNamedByTokenHex) {
  TempDir dir("km");
  auto km = KeyManager::Open(dir.sub("keys")).value();
  const keys::Token t = Tok(0xAB);
  ASSERT_TRUE(km->Create(t).ok());
  const std::string path = dir.sub("keys") + "/" + keys::TokenHex(t);
  EXPECT_EQ(km->PathOf(t), std::filesystem::canonical(path).string());
  EXPECT_EQ(keys::TokenHex(t), "abababababababababababababababab");
  const std::string bytes = ReadFile(path);
  ASSERT_EQ(bytes.size(), 32u);
  EXPECT_NE(bytes, std::string(32, '\0'));
  struct stat st;
  ASSERT_EQ(::stat(path.c_str(), &st), 0);
  EXPECT_EQ(st.st_mode & 0777, 0600u) << "key files are private";
  EXPECT_FALSE(std::filesystem::exists(path + ".tmp"));
  auto k = km->Get(t);
  ASSERT_TRUE(k.ok());
  EXPECT_EQ(std::string(reinterpret_cast<const char*>(k.value().data()), 32), bytes);
  EXPECT_FALSE(km->Create(t).ok()) << "one key per subject";
  // Two subjects get different keys.
  ASSERT_TRUE(km->Create(Tok(1)).ok());
  EXPECT_NE(km->Get(Tok(1)).value(), k.value());
}

TEST(KeyManager, GetReadsTheFileAfterARestartAndCacheIsBoundedLru) {
  TempDir dir("km");
  SubjectKey k1{};
  {
    auto km = KeyManager::Open(dir.sub("keys")).value();
    ASSERT_TRUE(km->Create(Tok(1)).ok());
    k1 = km->Get(Tok(1)).value();
  }
  auto km = KeyManager::Open(dir.sub("keys"), 2).value();
  EXPECT_FALSE(km->Cached(Tok(1)));
  EXPECT_EQ(km->Get(Tok(1)).value(), k1) << "read back from the file";
  EXPECT_TRUE(km->Cached(Tok(1)));
  ASSERT_TRUE(km->Create(Tok(2)).ok());
  (void)km->Get(Tok(1));  // 1 is now most recent
  ASSERT_TRUE(km->Create(Tok(3)).ok());
  EXPECT_EQ(km->CacheSize(), 2u);
  EXPECT_TRUE(km->Cached(Tok(1)));
  EXPECT_FALSE(km->Cached(Tok(2))) << "least recently used is evicted";
  EXPECT_EQ(km->Get(Tok(9)).status().code(), Code::kNotFound);
  km->Drop(Tok(1));
  EXPECT_FALSE(km->Cached(Tok(1)));
  EXPECT_TRUE(km->FileExists(Tok(1))) << "Drop only empties the cache";
}

TEST(KeyManager, RemoveZeroesThenUnlinksAndAMissingFileIsSuccess) {
  TempDir dir("km");
  auto km = KeyManager::Open(dir.sub("keys")).value();
  const keys::Token t = Tok(7);
  ASSERT_TRUE(km->Create(t).ok());
  // A second hard link shows what removal wrote into the file's bytes before the unlink.
  const std::string link = dir.sub("link");
  ASSERT_EQ(::link(km->PathOf(t).c_str(), link.c_str()), 0);
  ASSERT_TRUE(km->Remove(t).ok());
  EXPECT_FALSE(km->FileExists(t));
  EXPECT_FALSE(km->Cached(t));
  EXPECT_EQ(km->Get(t).status().code(), Code::kNotFound) << "lookup fails";
  EXPECT_EQ(ReadFile(link), std::string(32, '\0')) << "overwritten with zeros before unlink (D9)";
  EXPECT_TRUE(km->Remove(t).ok()) << "a missing key file counts as success";
}

class Codec : public ::testing::Test {
 protected:
  void SetUp() override {
    km_ = KeyManager::Open(dir_.sub("keys")).value();
    ASSERT_TRUE(km_->Create(token_).ok());
  }
  TempDir dir_{"codec"};
  std::unique_ptr<KeyManager> km_;
  keys::Token token_ = Tok(0x11);
};

TEST_F(Codec, RoundTripWithFreshNonces) {
  AesGcmCodec c(*km_);
  const std::string plain = "{\"cgpa\":9.2} and some filler";
  auto a = c.Seal(token_, 5, 6, plain).value();
  auto b = c.Seal(token_, 5, 6, plain).value();
  EXPECT_EQ(a.enc, 1);
  EXPECT_EQ(a.ciphertext.size(), plain.size());
  EXPECT_EQ(a.ciphertext.find("cgpa"), std::string::npos) << "payload is not stored in the clear";
  EXPECT_NE(a.nonce, b.nonce) << "fresh random nonce per payload";
  EXPECT_NE(a.ciphertext, b.ciphertext);
  EXPECT_EQ(c.Open(token_, 5, 6, a).value(), plain);
  EXPECT_EQ(c.Open(token_, 5, 6, b).value(), plain);
  EXPECT_EQ(c.Open(token_, 5, 6, c.Seal(token_, 5, 6, "").value()).value(), "");
}

TEST_F(Codec, TamperingOrWrongAssociatedDataFails) {
  AesGcmCodec c(*km_);
  ASSERT_TRUE(km_->Create(Tok(0x22)).ok());
  const auto good = c.Seal(token_, 5, 6, "payload bytes").value();
  auto bad = good;
  bad.ciphertext[0] ^= 1;
  EXPECT_FALSE(c.Open(token_, 5, 6, bad).ok()) << "modified ciphertext";
  bad = good;
  bad.tag[15] ^= 0x80;
  EXPECT_FALSE(c.Open(token_, 5, 6, bad).ok()) << "modified tag";
  bad = good;
  bad.nonce[0] ^= 1;
  EXPECT_FALSE(c.Open(token_, 5, 6, bad).ok()) << "modified nonce";
  EXPECT_FALSE(c.Open(token_, 5, 7, good).ok()) << "other version_id (AAD)";
  EXPECT_FALSE(c.Open(token_, 4, 6, good).ok()) << "other record_id (AAD)";
  EXPECT_EQ(c.Open(Tok(0x22), 5, 6, good).status().ToString(), "ERROR: payload authentication failed")
      << "other subject's key and token";
  auto plain = PlaintextCodec().Seal(token_, 5, 6, "x").value();
  EXPECT_FALSE(c.Open(token_, 5, 6, plain).ok()) << "enc = 0 under encryption";
  EXPECT_FALSE(PlaintextCodec().Open(token_, 5, 6, good).ok()) << "enc = 1 without encryption";
}

TEST_F(Codec, ACiphertextCapturedBeforeKeyRemovalCannotBeDecryptedAfter) {
  AesGcmCodec c(*km_);
  const auto copy = c.Seal(token_, 1, 1, "secret").value();
  ASSERT_TRUE(c.Open(token_, 1, 1, copy).ok());
  ASSERT_TRUE(km_->Remove(token_).ok());
  EXPECT_EQ(c.Open(token_, 1, 1, copy).status().code(), Code::kNotFound);
  // Even a key manager reopened on the same directory has nothing.
  auto again = KeyManager::Open(dir_.sub("keys")).value();
  EXPECT_EQ(AesGcmCodec(*again).Open(token_, 1, 1, copy).status().code(), Code::kNotFound);
}

// ------------------------------------------------------------ encrypted store ----

StoreOptions Encrypted(const std::string& keys_dir) {
  StoreOptions o;
  o.encrypt = true;
  o.keys_dir = keys_dir;
  return o;
}

TEST(EncryptedStore, KeyDirectoryMustBeOutsideTheDatabase) {
  TempDir dir("enc");
  SimClock clock(DayFromCivil(2027, 1, 1));
  TxTimeSource tx(clock);
  EXPECT_FALSE(Store::Open(dir.sub("db"), true, clock, tx, nullptr, Encrypted(dir.sub("db") + "/keys")).ok());
  EXPECT_FALSE(Store::Open(dir.sub("db"), true, clock, tx, nullptr, Encrypted(dir.sub("db"))).ok());
  EXPECT_FALSE(Store::Open(dir.sub("db"), true, clock, tx, nullptr, Encrypted("")).ok());
  EXPECT_TRUE(Store::Open(dir.sub("db"), true, clock, tx, nullptr, Encrypted(dir.sub("keys"))).ok());
}

TEST(EncryptedStore, WorkedExampleIsEncryptedAtRestAndReadableAfterRestart) {
  TempDir dir("enc");
  const Day jan1 = DayFromCivil(2027, 1, 1), mar1 = DayFromCivil(2027, 3, 1), mar5 = DayFromCivil(2027, 3, 5);
  SimClock clock(jan1);
  std::uint64_t rid = 0;
  keys::Token token{};
  {
    TxTimeSource tx(clock);
    auto store = Store::Open(dir.sub("db"), true, clock, tx, nullptr, Encrypted(dir.sub("keys"))).value();
    rid = store->insert_record("S000001", jan1, "CGPA=9.2", DayFromCivil(2027, 6, 30), 0).value();
    ASSERT_TRUE(clock.set_day(DayFromCivil(2027, 3, 10)).ok());
    ASSERT_EQ(store->correct("S000001", rid, mar1, kOpenValidEnd, "CGPA=9.5").value().size(), 2u);
    token = store->DumpAll().value().at(0).token;
    EXPECT_TRUE(store->key_manager()->FileExists(token));
    EXPECT_EQ(store->key_manager()->CacheSize(), 1u);
    ASSERT_TRUE(store->Close().ok());
  }
  // At rest: every version has enc = 1 and no payload bytes appear in any value.
  {
    rocksdb::DBOptions o;
    std::vector<std::string> names;
    ASSERT_TRUE(rocksdb::DB::ListColumnFamilies(o, dir.sub("db"), &names).ok());
    std::vector<rocksdb::ColumnFamilyDescriptor> cfs;
    for (auto& n : names) cfs.emplace_back(n, rocksdb::ColumnFamilyOptions());
    std::vector<rocksdb::ColumnFamilyHandle*> hs;
    rocksdb::DB* db = nullptr;
    ASSERT_TRUE(rocksdb::DB::OpenForReadOnly(o, dir.sub("db"), cfs, &hs, &db).ok());
    int versions = 0;
    for (std::size_t i = 0; i < hs.size(); ++i) {
      std::unique_ptr<rocksdb::Iterator> it(db->NewIterator(rocksdb::ReadOptions(), hs[i]));
      for (it->SeekToFirst(); it->Valid(); it->Next()) {
        EXPECT_EQ(it->value().ToString().find("CGPA"), std::string::npos) << names[i];
        if (names[i] == "versions") {
          ++versions;
          EXPECT_EQ(values::DecodeVersionValue(it->value().ToString()).value().sealed.enc, 1);
        }
      }
    }
    EXPECT_EQ(versions, 3);
    for (auto* h : hs) db->DestroyColumnFamilyHandle(h);
    delete db;
  }
  TxTimeSource tx(clock);
  auto store = Store::Open(dir.sub("db"), false, clock, tx, nullptr, Encrypted(dir.sub("keys"))).value();
  auto r1 = store->read_bitemporal("S000001", rid, mar5, MidnightOf(mar5) + 1);
  auto r2 = store->read_bitemporal("S000001", rid, mar5, MidnightOf(DayFromCivil(2027, 3, 11)));
  ASSERT_TRUE(r1.ok() && r2.ok());
  ASSERT_EQ(r1.value().size(), 1u);
  ASSERT_EQ(r2.value().size(), 1u);
  EXPECT_EQ(r1.value()[0].payload, "CGPA=9.2");
  EXPECT_EQ(r2.value()[0].payload, "CGPA=9.5");
  // A deleted key file makes the subject unreadable (an error, never plaintext).
  ASSERT_TRUE(store->key_manager()->Remove(token).ok());
  EXPECT_FALSE(store->history("S000001", rid).ok());
}

// The encrypted store gives exactly the plaintext store's results (and so the model's, T1)
// on the same generated operations, in configurations B/D vs A/C.
TEST(EncryptedStore, SameResultsAsThePlaintextStoreOnGeneratedOperations) {
  for (std::uint64_t seed : {1ull, 2ull}) {
    TempDir dir("enc");
    SimClock c1(DayFromCivil(2027, 1, 1)), c2(DayFromCivil(2027, 1, 1));
    TxTimeSource t1(c1), t2(c2);
    StoreDriver plain(c1, t1, dir.sub("plain"));
    StoreDriver enc(c2, t2, dir.sub("enc"), Encrypted(dir.sub("keys")));
    ASSERT_TRUE(plain.Open(true).ok());
    ASSERT_TRUE(enc.Open(true).ok());
    OpGenerator g1(seed), g2(seed);
    for (int i = 0; i < 800; ++i) {
      GenOp a = g1.next(), b = g2.next();
      OpOutcome oa = plain.Apply(a), ob = enc.Apply(b);
      ASSERT_EQ(oa.status, ob.status) << "op " << i;
      ASSERT_EQ(oa.ids, ob.ids) << "op " << i;
      if (i == 400) {
        ASSERT_TRUE(enc.Reopen().ok());
      }
    }
    auto da = plain.store().DumpAll().value(), db = enc.store().DumpAll().value();
    ASSERT_EQ(da.size(), db.size());
    for (std::size_t i = 0; i < da.size(); ++i) {
      EXPECT_EQ(da[i].external_id, db[i].external_id);
      EXPECT_EQ(da[i].s.version_count, db[i].s.version_count);
      ASSERT_EQ(da[i].records.size(), db[i].records.size());
      for (const auto& [rid, vs] : da[i].records) {
        auto h = enc.store().history(da[i].external_id, rid);
        ASSERT_TRUE(h.ok());
        EXPECT_EQ(h.value(), vs) << "versions and decrypted payloads equal";
      }
      EXPECT_TRUE(enc.store().key_manager()->FileExists(db[i].token));
    }
  }
}

}  // namespace
}  // namespace forgetlsm
