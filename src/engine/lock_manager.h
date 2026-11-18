// All locking of the engine in one place (spec section 9, docs/decisions.md ADR-8).
//
// Three kinds of lock:
//   1. External-ID stripes: 1,024 std::mutex, chosen by hashing the external ID.
//      Only insert_record takes one (exclusive), around "resolve or create the subject",
//      so two concurrent first inserts of one external ID create exactly one subject
//      (ADR-8 item 2; spec section 9 hashes the token, which a new subject does not have yet).
//   2. Subject stripes: 1,024 std::shared_mutex, chosen by the subject token (spec section 9).
//      Reads take it shared; insert and correct (later also set_retention, place_hold,
//      release_hold and erasure steps 2 and 3) take it exclusive. A collision of two
//      subjects on one stripe only causes waiting.
//   3. The commit mutex: one global std::mutex around "draw transaction time T, build the
//      WriteBatch, write it", so transaction times are strictly increasing in commit
//      order (D3). Reads never take it.
//
// LOCK ORDER (the only order allowed; checked at run time, a violation aborts):
//     external-ID stripe  ->  subject stripe  ->  commit mutex
// A thread holds at most one lock of each kind, and never takes a kind at or before
// one it already holds (for example no subject stripe while holding the commit mutex,
// no second subject stripe). Any lock may be skipped (correct starts at the subject
// stripe; reads take only the subject stripe). Guards release in reverse order.
//
// The guards below are the only way to take these locks. They are neither copyable
// nor movable; functions return them through guaranteed copy elision (C++17).
#pragma once

#include <array>
#include <cstddef>
#include <mutex>
#include <shared_mutex>
#include <string>

#include "engine/keys.h"

namespace forgetlsm {

class LockManager {
 public:
  static constexpr std::size_t kStripes = 1024;

  LockManager() = default;
  LockManager(const LockManager&) = delete;
  LockManager& operator=(const LockManager&) = delete;

  static std::size_t ExternalStripe(const std::string& external_id);
  static std::size_t SubjectStripe(const keys::Token& token);

  // Exclusive lock on the external-ID stripe of `external_id` (insert_record only).
  class ExternalGuard {
   public:
    ExternalGuard(LockManager& lm, const std::string& external_id);
    ~ExternalGuard();
    ExternalGuard(const ExternalGuard&) = delete;
    ExternalGuard& operator=(const ExternalGuard&) = delete;

   private:
    std::mutex& mu_;
  };

  enum class Mode { kShared, kExclusive };
  // Shared (reads) or exclusive (writes) lock on the subject stripe of `token`.
  class SubjectGuard {
   public:
    SubjectGuard(LockManager& lm, const keys::Token& token, Mode mode);
    ~SubjectGuard();
    SubjectGuard(const SubjectGuard&) = delete;
    SubjectGuard& operator=(const SubjectGuard&) = delete;

   private:
    std::shared_mutex& mu_;
    Mode mode_;
  };

  // The commit mutex: held while drawing T, building and writing the WriteBatch.
  class CommitGuard {
   public:
    explicit CommitGuard(LockManager& lm);
    ~CommitGuard();
    CommitGuard(const CommitGuard&) = delete;
    CommitGuard& operator=(const CommitGuard&) = delete;

   private:
    std::mutex& mu_;
  };

 private:
  std::array<std::mutex, kStripes> external_;
  std::array<std::shared_mutex, kStripes> subject_;
  std::mutex commit_;
};

}  // namespace forgetlsm
