// Cleanup scheduler (spec sections 6 steps 6-7 and 7; D13, D14, D15; ADR-14).
//
// Configurations C and D: jobs wait in an earliest-deadline-first queue (ties: older
// authorized_at). B worker threads (B = StoreOptions.cleanup_budget) each run one group
// at a time, so at most B jobs run at once. A group flushes every column family (waiting
// for completion), then runs CompactRange with bottommost_level_compaction = kForce on
// each range of its job(s), then the file check per job. Pass: COMPLETED (X follows Q).
// Fail: attempt + 1 (NEEDS_ATTENTION from cleanup_max_attempts on), retried after
// cleanup_retry_ms. Coalescing (flag): if at least two queued jobs have deadlines within
// the next coalesce_window_us, they run as one group with one CompactRange per column
// family over [smallest start, largest end] of their ranges, provided the approximate
// size of those spans is at most coalesce_max_bytes; otherwise they run separately in
// deadline order.
// Configurations A and B: no job; the file-check poller arrives in Prompt 12, so their
// requests rest at CLEANUP_PENDING until then.
#include <rocksdb/db.h>
#include <rocksdb/options.h>

#include <algorithm>

#include "engine/failpoint.h"
#include "engine/store.h"

namespace forgetlsm {

using values::RequestState;
using values::RequestValue;

namespace {

// Direct failpoint hit (compiled out of builds without FL_FAILPOINTS).
Status FpHit(const char* name, std::int64_t context) {
#ifdef FL_FAILPOINTS
  return failpoint::Hit(name, context);
#else
  (void)name;
  (void)context;
  return Status::Ok();
#endif
}

bool SkipCompaction(std::int64_t request_id) {
  // T12: an armed error at this failpoint skips the flush and compaction (not the check).
  return !FpHit("cleanup.skip_compaction", request_id).ok();
}

}  // namespace

void Store::EnqueueCleanup(CleanupJob job) const {
  // C, D: the scheduler takes it; A, B: the poller checks it (no flush, no compaction).
  std::lock_guard<std::mutex> g(cr_->mu);
  cr_->delayed.erase(job.request_id);
  for (auto it = cr_->queue.begin(); it != cr_->queue.end(); ++it) {
    if (it->second.request_id == job.request_id) {
      cr_->queue.erase(it);
      break;
    }
  }
  cr_->queue.emplace(std::make_tuple(job.deadline, job.authorized_at, job.request_id), std::move(job));
  cr_->work_cv.notify_one();
}

void Store::StartCleanupThreads() {
  if (options_.cleanup != CleanupMode::kPrioritized) {
    if (options_.filecheck_poll_ms > 0) cr_->workers.emplace_back([this] { PollerLoop(); });
    return;
  }
  const int b = std::max(1, options_.cleanup_budget);
  for (int i = 0; i < b; ++i) cr_->workers.emplace_back([this] { CleanupLoop(); });
}

void Store::StopCleanupThreads() {
  if (!cr_) return;
  {
    std::lock_guard<std::mutex> g(cr_->mu);
    cr_->stop = true;
    cr_->work_cv.notify_all();
    cr_->idle_cv.notify_all();
  }
  for (auto& t : cr_->workers) {
    if (t.joinable()) t.join();
  }
  cr_->workers.clear();
}

void Store::SetCleanupPaused(bool paused) {
  std::lock_guard<std::mutex> g(cr_->mu);
  cr_->paused = paused;
  cr_->work_cv.notify_all();
  cr_->idle_cv.notify_all();
}

CleanupStats Store::cleanup_stats() const {
  std::lock_guard<std::mutex> g(cr_->mu);
  return cr_->stats;
}

std::optional<FileCheckResult> Store::last_file_check(std::int64_t request_id) const {
  std::lock_guard<std::mutex> g(cr_->mu);
  auto it = cr_->last_check.find(request_id);
  if (it == cr_->last_check.end()) return std::nullopt;
  return it->second;
}

void Store::WaitForCleanupIdle() const {
  if (options_.cleanup != CleanupMode::kPrioritized) return;
  std::unique_lock<std::mutex> g(cr_->mu);
  cr_->idle_cv.wait(g, [&] {
    if (cr_->stop) return true;
    if (cr_->paused) return cr_->running == 0;
    return cr_->queue.empty() && cr_->delayed.empty() && cr_->running == 0;
  });
}

void Store::CleanupLoop() {
  std::unique_lock<std::mutex> g(cr_->mu);
  while (true) {
    const auto now = std::chrono::steady_clock::now();
    for (auto it = cr_->delayed.begin(); it != cr_->delayed.end();) {
      if (it->second.first <= now) {
        CleanupJob& j = it->second.second;
        cr_->queue.emplace(std::make_tuple(j.deadline, j.authorized_at, j.request_id), j);
        it = cr_->delayed.erase(it);
      } else {
        ++it;
      }
    }
    if (cr_->stop) break;
    if (cr_->paused || cr_->queue.empty()) {
      cr_->idle_cv.notify_all();
      if (cr_->paused || cr_->delayed.empty()) {
        cr_->work_cv.wait(g);
      } else {
        auto next = std::min_element(cr_->delayed.begin(), cr_->delayed.end(), [](const auto& a, const auto& b) {
          return a.second.first < b.second.first;
        });
        cr_->work_cv.wait_until(g, next->second.first);
      }
      continue;
    }
    // Earliest deadline first.
    std::vector<CleanupJob> group = {cr_->queue.begin()->second};
    cr_->queue.erase(cr_->queue.begin());
    bool merged = false;
    if (options_.coalesce) {
      const std::int64_t horizon = RealTimeUs() + options_.coalesce_window_us;
      if (group[0].deadline <= horizon) {
        std::vector<CleanupJob> more;
        for (const auto& [key, job] : cr_->queue) {
          if (job.deadline <= horizon) more.push_back(job);
        }
        if (!more.empty()) {
          // Size of the merged spans (files and memtables), one span per column family.
          std::vector<CleanupJob> candidate = group;
          candidate.insert(candidate.end(), more.begin(), more.end());
          std::map<int, keys::KeyRange> span;
          for (const CleanupJob& j : candidate) {
            for (const CleanupRange& r : SubjectCleanupRanges(j.token, j.external_id, true)) {
              auto it = span.find(r.cf);
              if (it == span.end()) {
                span[r.cf] = r.range;
              } else {
                it->second.start = std::min(it->second.start, r.range.start);
                it->second.end = std::max(it->second.end, r.range.end);
              }
            }
          }
          std::uint64_t bytes = 0;
          rocksdb::ColumnFamilyHandle* cfs[] = {db_->versions(), db_->subject_index(), db_->policy_state(),
                                                db_->audit_meta()};
          rocksdb::SizeApproximationOptions so;
          so.include_memtables = true;
          so.include_files = true;
          for (const auto& [cf, r] : span) {
            rocksdb::Range range(r.start, r.end);
            std::uint64_t size = 0;
            if (db_->raw()->GetApproximateSizes(so, cfs[cf], &range, 1, &size).ok()) bytes += size;
          }
          if (bytes <= options_.coalesce_max_bytes) {
            merged = true;
            for (const CleanupJob& j : more) {
              cr_->queue.erase(std::make_tuple(j.deadline, j.authorized_at, j.request_id));
            }
            group = std::move(candidate);
          }
        }
      }
    }
    ++cr_->running;
    cr_->stats.max_running = std::max(cr_->stats.max_running, cr_->running);
    ++cr_->stats.groups_started;
    if (merged) {
      ++cr_->stats.merged_groups;
      cr_->stats.merged.emplace_back();
      for (const CleanupJob& j : group) cr_->stats.merged.back().push_back(j.request_id);
    }
    for (const CleanupJob& j : group) {
      ++cr_->stats.jobs_started;
      cr_->stats.start_order.push_back(j.request_id);
    }
    g.unlock();
    std::vector<CleanupJob> failed = RunCleanupGroup(group, merged);
    g.lock();
    --cr_->running;
    const auto retry_at = std::chrono::steady_clock::now() + std::chrono::milliseconds(options_.cleanup_retry_ms);
    for (CleanupJob& j : failed) cr_->delayed[j.request_id] = {retry_at, std::move(j)};
    cr_->idle_cv.notify_all();
    cr_->work_cv.notify_all();
  }
  cr_->idle_cv.notify_all();
}

std::vector<Store::CleanupJob> Store::RunCleanupGroup(const std::vector<CleanupJob>& group, bool merged) {
  for (const CleanupJob& j : group) {
    (void)FpHit("cleanup.job_start", j.request_id);  // observation
    auto q = ReadRequest(j.request_id);
    Emit(EventType::kCleanupStarted, j.request_id, j.token, {{"attempt", JInt(q.ok() ? q.value().attempt : 0)}});
  }
  rocksdb::ColumnFamilyHandle* cfs[] = {db_->versions(), db_->subject_index(), db_->policy_state(),
                                        db_->audit_meta()};
  bool skip = false;
  for (const CleanupJob& j : group) skip = SkipCompaction(j.request_id) || skip;
  std::uint64_t calls = 0, escalations = 0;
  auto co_escalate = [] {
    rocksdb::CompactRangeOptions c;
    c.bottommost_level_compaction = rocksdb::BottommostLevelCompaction::kForce;
    c.exclusive_manual_compaction = false;
    return c;
  };
  if (!skip) {
    // D14: flush every column family and wait, then CompactRange (kForce) per range.
    rocksdb::FlushOptions fo;
    fo.wait = true;
    std::vector<rocksdb::ColumnFamilyHandle*> all = {db_->raw()->DefaultColumnFamily(), cfs[0], cfs[1], cfs[2],
                                                     cfs[3]};
    (void)db_->raw()->Flush(fo, all);  // an error shows up as a failed file check
    rocksdb::CompactRangeOptions co;
    co.bottommost_level_compaction = rocksdb::BottommostLevelCompaction::kForce;
    co.exclusive_manual_compaction = false;  // B jobs may compact at the same time
    auto compact = [&](int cf, const keys::KeyRange& r) {
      rocksdb::Slice b(r.start), e(r.end);
      (void)db_->raw()->CompactRange(co, cfs[cf], &b, &e);
      ++calls;
    };
    if (merged) {
      std::map<int, keys::KeyRange> span;
      for (const CleanupJob& j : group) {
        for (const CleanupRange& r : SubjectCleanupRanges(j.token, j.external_id, true)) {
          auto it = span.find(r.cf);
          if (it == span.end()) {
            span[r.cf] = r.range;
          } else {
            it->second.start = std::min(it->second.start, r.range.start);
            it->second.end = std::max(it->second.end, r.range.end);
          }
        }
      }
      for (const auto& [cf, r] : span) compact(cf, r);
    } else {
      for (const CleanupJob& j : group) {
        for (const CleanupRange& r : SubjectCleanupRanges(j.token, j.external_id, true)) compact(r.cf, r.range);
      }
    }
  }
  if (!skip) {
    // ADR-23 option (a): with many subjects tombstoned at once, files keep range deletions
    // of other subjects that overlap this job's ranges, and the conservative rule (ADR-14
    // item 3) fails the check. While the only failure is such a file, compact that file's
    // whole key range (kForce) and look again; bounded, the counted check below decides.
    for (int round = 0; round < 0; ++round) {
      bool escalated = false;
      for (const CleanupJob& j : group) {
        const FileCheckResult pre = RunFileCheck(*db_, j.token, j.external_id, j.snapshot_floor);
        if (!pre.range_deletion_hit) continue;
        std::vector<rocksdb::LiveFileMetaData> live;
        db_->raw()->GetLiveFilesMetaData(&live);
        for (const auto& m : live) {
          if (m.file_number != pre.hit_file) continue;
          const int cf = m.column_family_name == "versions"        ? 0
                         : m.column_family_name == "subject_index" ? 1
                         : m.column_family_name == "policy_state"  ? 2
                                                                   : 3;
          rocksdb::Slice b(m.smallestkey), e(m.largestkey);
          (void)db_->raw()->CompactRange(co_escalate(), cfs[cf], &b, &e);
          ++calls;
          ++escalations;
          escalated = true;
        }
      }
      if (!escalated) break;
    }
  }
  if (!skip) {
    // The flush leaves the old WAL and the compaction leaves the input SSTs obsolete;
    // RocksDB deletes them later in the background. Re-enabling file deletions runs a
    // full obsolete-file scan and purge in this thread, so the check sees only files
    // that are still in use (ADR-14 item 4).
    if (db_->raw()->DisableFileDeletions().ok()) (void)db_->raw()->EnableFileDeletions();
  }
  {
    std::lock_guard<std::mutex> g(cr_->mu);
    cr_->stats.compact_range_calls += calls;
    cr_->stats.escalated_compactions += escalations;
  }
  std::vector<CleanupJob> failed;
  for (const CleanupJob& j : group) {
    if (!CompleteOrFail(j)) failed.push_back(j);
  }
  return failed;
}

FileCheckResult Store::inspect_files(const keys::Token& token) const {
  NoteOperation();
  // The external ID of this token's request, if this process read it at step 5 (D22), and
  // the sequence number of its block commit (ADR-17 item 1).
  std::map<std::int64_t, std::string> known;
  std::map<std::int64_t, std::uint64_t> blocks;
  {
    std::lock_guard<std::mutex> g(er_->mu);
    known = er_->external_ids;
    blocks = er_->block_seq;
  }
  std::optional<std::string> ext;
  std::optional<std::uint64_t> floor;
  std::set<std::int64_t> ids;
  for (const auto& [id, e] : known) ids.insert(id);
  for (const auto& [id, seq] : blocks) ids.insert(id);
  for (std::int64_t id : ids) {
    auto q = ReadRequest(id);
    if (!q.ok() || q.value().token != token) continue;
    if (auto b = blocks.find(id); b != blocks.end()) floor = b->second;
    if (auto e = known.find(id); e != known.end()) ext = e->second;
  }
  return RunFileCheck(*db_, token, ext, floor);
}

int Store::PollFileChecks() {
  if (options_.cleanup == CleanupMode::kPrioritized) return 0;
  std::lock_guard<std::mutex> round(cr_->poll_mu);
  std::vector<CleanupJob> jobs;
  {
    std::lock_guard<std::mutex> g(cr_->mu);
    for (const auto& [key, job] : cr_->queue) jobs.push_back(job);
  }
  int completed = 0;
  for (const CleanupJob& j : jobs) {
    bool first = false;
    {
      std::lock_guard<std::mutex> g(cr_->mu);
      first = cr_->poll_started.insert(j.request_id).second;
      if (first) {
        ++cr_->stats.jobs_started;
        cr_->stats.start_order.push_back(j.request_id);
      }
    }
    if (first) Emit(EventType::kCleanupStarted, j.request_id, j.token, {{"attempt", JInt(0)}});
    // A failed poll is not an attempt: no Q write (it would put the token back in the WAL
    // every second), no event (ADR-16 item 1).
    if (CompleteOrFail(j, false)) {
      ++completed;
      std::lock_guard<std::mutex> g(cr_->mu);
      cr_->queue.erase(std::make_tuple(j.deadline, j.authorized_at, j.request_id));
      cr_->poll_started.erase(j.request_id);
    }
  }
  return completed;
}

void Store::PollerLoop() {
  std::unique_lock<std::mutex> g(cr_->mu);
  while (!cr_->stop) {
    cr_->work_cv.wait_for(g, std::chrono::milliseconds(options_.filecheck_poll_ms));
    if (cr_->stop) break;
    g.unlock();
    (void)PollFileChecks();
    g.lock();
  }
}

// Step 7: file check; COMPLETED on pass, attempt + 1 on failure. Returns true when done
// (passed, or the request is no longer CLEANUP_PENDING).
bool Store::CompleteOrFail(const CleanupJob& job, bool count_failure) {
  const FileCheckResult fc = RunFileCheck(*db_, job.token, job.external_id, job.snapshot_floor);
  {
    std::lock_guard<std::mutex> g(cr_->mu);
    cr_->last_check[job.request_id] = fc;
    if (fc.passed()) ++cr_->stats.checks_passed;
    else ++cr_->stats.checks_failed;
  }
  auto q = ReadRequest(job.request_id);
  if (!q.ok()) return q.status().code() == Code::kNotFound;  // unknown: drop; I/O error: retry
  if (q.value().state != RequestState::kCleanupPending) return true;
  RequestValue v = q.value();
  if (fc.passed()) {
    const std::int64_t now = RealTimeUs();
    const bool missed = now > v.deadline;
    if (missed) {
      std::lock_guard<std::mutex> g(cr_->mu);
      ++cr_->stats.deadline_missed;
      cr_->stats.last_lateness_us = now - v.deadline;
    }
    if (!FpHit("cleanup.before_complete", job.request_id).ok()) return false;
    v.state = RequestState::kCompleted;
    v.last_error = 0;
    auto t = CommitRequest(job.request_id, v, true, [&](TxTime at) { v.completed_at = at; });
    if (!t.ok()) return false;
    // DEADLINE_MISSED with the lateness, logged before CLEANUP_COMPLETED (spec section 7).
    if (missed) Emit(EventType::kDeadlineMissed, job.request_id, job.token, {{"lateness_us", JInt(now - v.deadline)}});
    Emit(EventType::kCleanupCompleted, job.request_id, job.token,
         {{"duration_us", JInt(fc.duration_us)},
          {"entries_scanned", JInt(static_cast<std::int64_t>(fc.entries_scanned))},
          {"external_id_checked", json::Value::Bool(fc.external_id_checked)},
          {"files_scanned", JInt(static_cast<std::int64_t>(fc.files_scanned))},
          {"hits", JInt(static_cast<std::int64_t>(fc.hits))}});
    return true;
  }
  if (!count_failure) return false;
  // CLEANUP_CHECK_FAILED: attempt + 1, NEEDS_ATTENTION after the limit.
  v.attempt += 1;
  if (static_cast<int>(v.attempt) >= options_.cleanup_max_attempts) v.needs_attention = true;
  if (CommitRequest(job.request_id, v, false, nullptr).ok()) {
    Emit(EventType::kCleanupCheckFailed, job.request_id, job.token,
         {{"attempt", JInt(v.attempt)}, {"reason", JStr(FileCheckOutcomeName(fc.outcome))}});
  }
  return false;
}

}  // namespace forgetlsm
