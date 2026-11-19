// Key Manager (spec D6, D9; ADR-12): one AES-256 key per subject, one 32-byte file per
// subject named by the token's lower-case hex, in a directory OUTSIDE the RocksDB
// directory. No backup or other copy of any key exists.
//
//   Create  random key (RAND_bytes) -> "<hex>.tmp", fsync, rename to "<hex>", fsync dir.
//           Fails if the subject already has a key file.
//   Get     from the in-memory cache, else read the file (NOT_FOUND if it is absent).
//   Drop    removes the subject from the cache (spec section 6 step 3); the cached bytes
//           are zeroed. Eviction (LRU, bounded) zeroes too.
//   Remove  Drop, then overwrite the file with zeros, fsync, unlink, fsync the directory
//           (D9). A missing file counts as success (spec section 6 step 4 recovery).
//
// Thread-safe. Its mutex is a leaf lock (never held while taking another lock).
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <string>

#include "engine/keys.h"
#include "engine/status.h"

namespace forgetlsm {

constexpr std::size_t kSubjectKeySize = 32;
using SubjectKey = std::array<std::uint8_t, kSubjectKeySize>;

class KeyManager {
 public:
  static constexpr std::size_t kDefaultCacheCapacity = 4096;

  // Creates `dir` if missing (mode 0700).
  static Result<std::unique_ptr<KeyManager>> Open(const std::string& dir,
                                                   std::size_t cache_capacity = kDefaultCacheCapacity);
  ~KeyManager();
  KeyManager(const KeyManager&) = delete;
  KeyManager& operator=(const KeyManager&) = delete;

  Status Create(const keys::Token& token);
  Result<SubjectKey> Get(const keys::Token& token);
  void Drop(const keys::Token& token);
  Status Remove(const keys::Token& token);

  bool FileExists(const keys::Token& token) const;
  bool Cached(const keys::Token& token) const;
  std::size_t CacheSize() const;
  std::string PathOf(const keys::Token& token) const;
  const std::string& dir() const { return dir_; }

 private:
  KeyManager() = default;
  void InsertLocked(const keys::Token& token, const SubjectKey& key);
  void EraseLocked(const keys::Token& token);

  std::string dir_;
  std::size_t capacity_ = kDefaultCacheCapacity;
  mutable std::mutex mu_;
  std::list<keys::Token> lru_;  // front = most recently used
  struct Entry {
    SubjectKey key;
    std::list<keys::Token>::iterator pos;
  };
  std::map<keys::Token, Entry> cache_;
};

}  // namespace forgetlsm
