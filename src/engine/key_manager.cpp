#include "engine/key_manager.h"

#include <fcntl.h>
#include <openssl/crypto.h>
#include <openssl/rand.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <filesystem>

namespace forgetlsm {

namespace {

Status Errno(const std::string& what) { return Status::Error(what + ": " + std::strerror(errno)); }

Status FsyncDir(const std::string& dir) {
  int fd = ::open(dir.c_str(), O_RDONLY | O_DIRECTORY);
  if (fd < 0) return Errno("open key directory " + dir);
  const int rc = ::fsync(fd);
  ::close(fd);
  return rc == 0 ? Status::Ok() : Errno("fsync key directory");
}

Status WriteAll(int fd, const std::uint8_t* p, std::size_t n) {
  while (n > 0) {
    const ssize_t w = ::write(fd, p, n);
    if (w < 0) {
      if (errno == EINTR) continue;
      return Errno("write key file");
    }
    p += w;
    n -= static_cast<std::size_t>(w);
  }
  return Status::Ok();
}

}  // namespace

Result<std::unique_ptr<KeyManager>> KeyManager::Open(const std::string& dir, std::size_t cache_capacity) {
  std::error_code ec;
  std::filesystem::create_directories(dir, ec);
  if (ec) return Status::Error("create key directory " + dir + ": " + ec.message());
  ::chmod(dir.c_str(), 0700);
  std::unique_ptr<KeyManager> km(new KeyManager());
  km->dir_ = std::filesystem::canonical(dir, ec).string();
  if (ec) return Status::Error("key directory " + dir + ": " + ec.message());
  km->capacity_ = cache_capacity == 0 ? 1 : cache_capacity;
  return km;
}

KeyManager::~KeyManager() {
  std::lock_guard<std::mutex> g(mu_);
  for (auto& [t, e] : cache_) OPENSSL_cleanse(e.key.data(), e.key.size());
}

std::string KeyManager::PathOf(const keys::Token& token) const { return dir_ + "/" + keys::TokenHex(token); }

bool KeyManager::FileExists(const keys::Token& token) const {
  struct stat st;
  return ::stat(PathOf(token).c_str(), &st) == 0;
}

Status KeyManager::Create(const keys::Token& token) {
  const std::string path = PathOf(token);
  if (FileExists(token)) return Status::Error("subject already has a key file");
  SubjectKey key{};
  if (RAND_bytes(key.data(), static_cast<int>(key.size())) != 1) return Status::Error("RAND_bytes failed");
  const std::string tmp = path + ".tmp";
  int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
  if (fd < 0) return Errno("create key file");
  Status st = WriteAll(fd, key.data(), key.size());
  if (st.ok() && ::fsync(fd) != 0) st = Errno("fsync key file");
  ::close(fd);
  if (st.ok() && ::rename(tmp.c_str(), path.c_str()) != 0) st = Errno("rename key file");
  if (st.ok()) st = FsyncDir(dir_);
  if (!st.ok()) {
    ::unlink(tmp.c_str());
    OPENSSL_cleanse(key.data(), key.size());
    return st;
  }
  std::lock_guard<std::mutex> g(mu_);
  InsertLocked(token, key);
  OPENSSL_cleanse(key.data(), key.size());
  return Status::Ok();
}

Result<SubjectKey> KeyManager::Get(const keys::Token& token) {
  {
    std::lock_guard<std::mutex> g(mu_);
    auto it = cache_.find(token);
    if (it != cache_.end()) {
      lru_.splice(lru_.begin(), lru_, it->second.pos);
      return it->second.key;
    }
  }
  int fd = ::open(PathOf(token).c_str(), O_RDONLY);
  if (fd < 0) {
    if (errno == ENOENT) return Status::NotFound("no key for subject");
    return Errno("open key file");
  }
  SubjectKey key{};
  std::size_t got = 0;
  while (got < key.size()) {
    const ssize_t r = ::read(fd, key.data() + got, key.size() - got);
    if (r < 0 && errno == EINTR) continue;
    if (r <= 0) break;
    got += static_cast<std::size_t>(r);
  }
  std::uint8_t extra;
  const bool longer = ::read(fd, &extra, 1) > 0;
  ::close(fd);
  if (got != key.size() || longer) {
    OPENSSL_cleanse(key.data(), key.size());
    return Status::Error("key file does not hold exactly 32 bytes");
  }
  std::lock_guard<std::mutex> g(mu_);
  InsertLocked(token, key);
  return key;
}

void KeyManager::InsertLocked(const keys::Token& token, const SubjectKey& key) {
  auto it = cache_.find(token);
  if (it != cache_.end()) {
    it->second.key = key;
    lru_.splice(lru_.begin(), lru_, it->second.pos);
    return;
  }
  while (cache_.size() >= capacity_) EraseLocked(lru_.back());
  lru_.push_front(token);
  cache_.emplace(token, Entry{key, lru_.begin()});
}

void KeyManager::EraseLocked(const keys::Token& token) {
  auto it = cache_.find(token);
  if (it == cache_.end()) return;
  OPENSSL_cleanse(it->second.key.data(), it->second.key.size());  // zeroed on eviction (D9)
  lru_.erase(it->second.pos);
  cache_.erase(it);
}

void KeyManager::Drop(const keys::Token& token) {
  std::lock_guard<std::mutex> g(mu_);
  EraseLocked(token);
}

Status KeyManager::Remove(const keys::Token& token) {
  Drop(token);
  const std::string path = PathOf(token);
  int fd = ::open(path.c_str(), O_WRONLY);
  if (fd < 0) {
    if (errno == ENOENT) return Status::Ok();  // already removed: success (spec 6 step 4)
    return Errno("open key file for removal");
  }
  const SubjectKey zeros{};
  Status st = WriteAll(fd, zeros.data(), zeros.size());
  if (st.ok() && ::fsync(fd) != 0) st = Errno("fsync zeroed key file");
  ::close(fd);
  if (!st.ok()) return st;
  if (::unlink(path.c_str()) != 0 && errno != ENOENT) return Errno("unlink key file");
  return FsyncDir(dir_);
}

bool KeyManager::Cached(const keys::Token& token) const {
  std::lock_guard<std::mutex> g(mu_);
  return cache_.count(token) != 0;
}

std::size_t KeyManager::CacheSize() const {
  std::lock_guard<std::mutex> g(mu_);
  return cache_.size();
}

}  // namespace forgetlsm
