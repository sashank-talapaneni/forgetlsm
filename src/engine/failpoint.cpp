#include "engine/failpoint.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <map>
#include <mutex>

namespace forgetlsm::failpoint {

namespace {

enum class Action { kError, kThrow, kPause, kCallback };

struct Point {
  Action action = Action::kError;
  Status status;
  std::function<void(std::int64_t)> fn;
  int remaining = -1;     // fires left; -1 = unlimited
  int hits = 0;
  int paused = 0;         // threads blocked at this point
  std::uint64_t generation = 0;  // bumped on release/disarm: paused threads wake up
};

struct Registry {
  std::mutex mu;
  std::condition_variable cv;
  std::map<std::string, Point> points;
  std::map<std::string, int> hit_counts;  // kept after disarm for HitCount
  std::uint64_t next_generation = 1;
};

Registry& R() {
  static Registry* r = new Registry();  // never destroyed: safe during static teardown
  return *r;
}

std::atomic<int> g_armed{0};  // number of armed points; fast path when 0

void ArmLocked(Registry& r, const std::string& name, Point p) {
  auto it = r.points.find(name);
  if (it == r.points.end()) {
    g_armed.fetch_add(1, std::memory_order_relaxed);
  } else {
    p.paused = it->second.paused;
  }
  p.generation = r.next_generation++;
  r.points[name] = std::move(p);
  r.hit_counts[name] = 0;
  r.cv.notify_all();
}

void DisarmLocked(Registry& r, const std::string& name) {
  if (r.points.erase(name) > 0) g_armed.fetch_sub(1, std::memory_order_relaxed);
  r.cv.notify_all();
}

}  // namespace

void ArmError(const std::string& name, Status status, int times) {
  Registry& r = R();
  std::lock_guard<std::mutex> lock(r.mu);
  Point p;
  p.action = Action::kError;
  p.status = status.ok() ? Status::Error("failpoint " + name) : std::move(status);
  p.remaining = times;
  ArmLocked(r, name, std::move(p));
}

void ArmThrow(const std::string& name, int times) {
  Registry& r = R();
  std::lock_guard<std::mutex> lock(r.mu);
  Point p;
  p.action = Action::kThrow;
  p.remaining = times;
  ArmLocked(r, name, std::move(p));
}

void ArmPause(const std::string& name, int times) {
  Registry& r = R();
  std::lock_guard<std::mutex> lock(r.mu);
  Point p;
  p.action = Action::kPause;
  p.remaining = times;
  ArmLocked(r, name, std::move(p));
}

void ArmCallback(const std::string& name, std::function<void(std::int64_t)> fn, int times) {
  Registry& r = R();
  std::lock_guard<std::mutex> lock(r.mu);
  Point p;
  p.action = Action::kCallback;
  p.fn = std::move(fn);
  p.remaining = times;
  ArmLocked(r, name, std::move(p));
}

void Disarm(const std::string& name) {
  Registry& r = R();
  std::lock_guard<std::mutex> lock(r.mu);
  DisarmLocked(r, name);
}

void DisarmAll() {
  Registry& r = R();
  std::lock_guard<std::mutex> lock(r.mu);
  g_armed.fetch_sub(static_cast<int>(r.points.size()), std::memory_order_relaxed);
  r.points.clear();
  r.cv.notify_all();
}

bool WaitUntilPaused(const std::string& name, int timeout_ms) {
  Registry& r = R();
  std::unique_lock<std::mutex> lock(r.mu);
  return r.cv.wait_for(lock, std::chrono::milliseconds(timeout_ms), [&] {
    auto it = r.points.find(name);
    return it != r.points.end() && it->second.paused > 0;
  });
}

void Release(const std::string& name) { Disarm(name); }

int HitCount(const std::string& name) {
  Registry& r = R();
  std::lock_guard<std::mutex> lock(r.mu);
  auto it = r.hit_counts.find(name);
  return it == r.hit_counts.end() ? 0 : it->second;
}

Status Hit(const char* name, std::int64_t context) {
  if (g_armed.load(std::memory_order_relaxed) == 0) return Status::Ok();
  Registry& r = R();
  std::unique_lock<std::mutex> lock(r.mu);
  auto it = r.points.find(name);
  if (it == r.points.end()) return Status::Ok();
  Point& p = it->second;
  ++p.hits;
  ++r.hit_counts[name];
  if (p.remaining == 0) return Status::Ok();
  if (p.remaining > 0) --p.remaining;
  switch (p.action) {
    case Action::kError:
      return p.status;
    case Action::kThrow:
      throw FailpointThrow(name);
    case Action::kCallback: {
      auto fn = p.fn;  // the callback runs without the registry lock
      lock.unlock();
      fn(context);
      return Status::Ok();
    }
    case Action::kPause: {
      const std::string key = name;
      const std::uint64_t gen = p.generation;
      ++p.paused;
      r.cv.notify_all();
      // Wake when the point is disarmed/released or re-armed (new generation).
      r.cv.wait(lock, [&] {
        auto cur = r.points.find(key);
        return cur == r.points.end() || cur->second.generation != gen;
      });
      auto cur = r.points.find(key);
      if (cur != r.points.end()) --cur->second.paused;
      return Status::Ok();
    }
  }
  return Status::Ok();
}

}  // namespace forgetlsm::failpoint
