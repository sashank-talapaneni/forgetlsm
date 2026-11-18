#include "engine/lock_manager.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>

namespace forgetlsm {

namespace {

// Lock kinds in the only allowed order (lock_manager.h). held_level is the highest
// kind this thread holds (0 = none); a new lock must be of a higher kind.
enum Level : int { kNone = 0, kExternal = 1, kSubject = 2, kCommit = 3 };
thread_local int held_level = kNone;

const char* LevelName(int l) {
  switch (l) {
    case kExternal: return "external-ID stripe";
    case kSubject: return "subject stripe";
    case kCommit: return "commit mutex";
    default: return "nothing";
  }
}

// Returns the previous level, to be restored on release.
int Enter(int level) {
  if (held_level >= level) {
    std::fprintf(stderr,
                 "forgetlsm: lock order violation: taking the %s while holding the %s "
                 "(order: external-ID stripe -> subject stripe -> commit mutex)\n",
                 LevelName(level), LevelName(held_level));
    std::abort();
  }
  const int prev = held_level;
  held_level = level;
  return prev;
}

// Guards are scoped, so they release in reverse order: releasing a lock of kind L
// restores the level the thread had just before taking it (saved[L]).
thread_local int saved[4] = {kNone, kNone, kNone, kNone};

void Push(int level) { saved[level] = Enter(level); }
void Pop(int level) { held_level = saved[level]; }

}  // namespace

std::size_t LockManager::ExternalStripe(const std::string& external_id) {
  return std::hash<std::string>{}(external_id) % kStripes;
}

std::size_t LockManager::SubjectStripe(const keys::Token& token) {
  // The token is 128 random bits (D5): its first 8 bytes are already uniform.
  std::uint64_t h = 0;
  std::memcpy(&h, token.data(), sizeof h);
  return static_cast<std::size_t>(h % kStripes);
}

LockManager::ExternalGuard::ExternalGuard(LockManager& lm, const std::string& external_id)
    : mu_(lm.external_[ExternalStripe(external_id)]) {
  Push(kExternal);
  mu_.lock();
}
LockManager::ExternalGuard::~ExternalGuard() {
  mu_.unlock();
  Pop(kExternal);
}

LockManager::SubjectGuard::SubjectGuard(LockManager& lm, const keys::Token& token, Mode mode)
    : mu_(lm.subject_[SubjectStripe(token)]), mode_(mode) {
  Push(kSubject);
  if (mode_ == Mode::kShared) {
    mu_.lock_shared();
  } else {
    mu_.lock();
  }
}
LockManager::SubjectGuard::~SubjectGuard() {
  if (mode_ == Mode::kShared) {
    mu_.unlock_shared();
  } else {
    mu_.unlock();
  }
  Pop(kSubject);
}

LockManager::CommitGuard::CommitGuard(LockManager& lm) : mu_(lm.commit_) {
  Push(kCommit);
  mu_.lock();
}
LockManager::CommitGuard::~CommitGuard() {
  mu_.unlock();
  Pop(kCommit);
}

}  // namespace forgetlsm
