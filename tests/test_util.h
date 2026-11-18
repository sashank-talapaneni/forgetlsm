// Small helpers shared by tests.
#pragma once

#include <stdlib.h>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <system_error>

namespace forgetlsm::testing {

// Worker threads for tests: FL_JOBS if set (>= 1), else 3. Never hardware_concurrency:
// the laptop shuts down from heat at 22 threads (STATUS.md, ADR-8 item 7).
inline unsigned FlJobs() {
  if (const char* env = std::getenv("FL_JOBS")) {
    long v = std::strtol(env, nullptr, 10);
    if (v >= 1) return static_cast<unsigned>(v);
  }
  return 3;
}
// Concurrency tests need at least two threads (ADR-8 item 7).
inline unsigned ConcurrencyThreads() { return std::max(2u, FlJobs()); }

// A fresh directory under the system temp dir, removed (recursively) on destruction.
class TempDir {
 public:
  explicit TempDir(const std::string& tag = "fl") {
    std::string templ =
        (std::filesystem::temp_directory_path() / ("forgetlsm-" + tag + "-XXXXXX")).string();
    char* made = mkdtemp(templ.data());
    if (made != nullptr) path_ = made;
  }
  ~TempDir() {
    std::error_code ec;
    if (!path_.empty()) std::filesystem::remove_all(path_, ec);
  }
  TempDir(const TempDir&) = delete;
  TempDir& operator=(const TempDir&) = delete;

  bool ok() const { return !path_.empty(); }
  const std::string& path() const { return path_; }
  std::string sub(const std::string& name) const { return path_ + "/" + name; }

 private:
  std::string path_;
};

}  // namespace forgetlsm::testing
