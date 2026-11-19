// The bitemporal store on RocksDB (spec sections 2-4). Same behaviour as the
// ReferenceModel (model.h), checked by the differential test (T1).
//
// Every write is one WriteBatch with one transaction time from the injected
// TxTimeSource (D3). Reads take a RocksDB snapshot so they see one consistent state.
// Conventions as in the model: ADR-5 (ordinals, empty results, failed operations draw
// no transaction time), ADR-6 (value bytes).
//
// Concurrency (spec section 9, ADR-8, lock_manager.h): writes take the subject stripe
// exclusive (insert first takes the external-ID stripe), then the commit mutex around
// drawing T, building and writing the batch. Reads take the subject stripe shared and
// read under a RocksDB snapshot taken while holding it. Failpoints: failpoint.h.
//
// Erasure check (spec section 3): every read and write reads the subject's X entry under
// the subject lock (shared for reads, exclusive for writes). With an X entry, reads
// return ERASED and writes SUBJECT_ERASING; release_hold is the exception (ADR-10 item 4).
//
// Erasure (spec section 6, ADR-1, ADR-11; erasure.cpp): request_erasure runs step 1 and
// returns; one erasure worker thread runs steps 2-3 (later 2-5) in request order; one
// recheck-timer thread queues POSTPONED requests whose recheck_day has come. Recovery on
// Open reads every Q entry and resumes (AUTHORIZED -> step 3 before Open returns).
// Every erasure state write is one synchronous WriteBatch with its own T.
// Not yet: steps 4-7 (Prompts 8-12), encryption (Prompt 8).
#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include "engine/bitemporal.h"
#include "engine/clock.h"
#include "engine/audit.h"
#include "engine/db.h"
#include "engine/filecheck.h"
#include "engine/key_manager.h"
#include "engine/keys.h"
#include "engine/lock_manager.h"
#include "engine/payload_codec.h"
#include "engine/policy.h"
#include "engine/status.h"
#include "engine/value_codec.h"

namespace rocksdb {
class WriteBatch;
}

namespace forgetlsm {

// status_by_token result (spec section 3): the only answer about a subject once its
// external ID mapping is gone.
struct TokenStatus {
  enum class Kind { kActive, kErased };
  Kind kind = Kind::kActive;
  std::int64_t request_id = 0;          // ERASED: from the X entry
  values::RequestState state = values::RequestState::kAccessBlocked;  // ERASED: X state
  std::optional<TxTime> erased_at;      // ERASED and tombstoned: from the M marker
  std::optional<std::uint64_t> versions_erased;
  std::string ToString() const;         // "ACTIVE" or "ERASED request=... erased_at=..."
};

// Configuration flags (D19, Evaluation section 3): A = encrypt off + background cleanup,
// B = on + background, C = off + prioritized, D = on + prioritized.
enum class CleanupMode { kBackground, kPrioritized };

struct StoreOptions {
  // Encryption (D7, D9). On: per-subject keys in keys_dir (must be outside the database
  // directory) and the AES-256-GCM codec; off: PlaintextCodec, no key files. Chosen at open.
  bool encrypt = false;
  std::string keys_dir;
  CleanupMode cleanup = CleanupMode::kPrioritized;
  // Test-only lower limit for the per-commit version check (ADR-5 item 3); clamped to 1..255.
  int max_versions_per_commit = kMaxVersionsPerCommit;
  // D_cleanup (D13): deadline = real time at authorization + this. Default 5 s.
  std::int64_t cleanup_deadline_us = 5'000'000;
  // Real time in microseconds for the deadline (D13). Empty = std::chrono::system_clock.
  // Tests inject a fixed function so Q entries are deterministic (ADR-11 item 1).
  std::function<std::int64_t()> real_time_us;
  // Recheck timer real-time poll interval; 0 = off (default; notify-driven only,
  // ADR-11 item 4). serve and fl_bench with --clock real set 1000.
  int recheck_poll_ms = 0;
  // Delay before an erasure step that failed with an error is retried (spec section 6: 1 s).
  int step_retry_ms = 1000;
  // Cleanup scheduler (spec section 7, configurations C and D; ADR-14).
  int cleanup_budget = 1;                  // B: worker threads = jobs running at once
  bool coalesce = false;                   // coalescing flag (off by default)
  std::int64_t coalesce_window_us = 5'000'000;           // deadlines within the next 5 s
  std::uint64_t coalesce_max_bytes = 128ull << 20;       // merged span limit, 128 MiB
  int cleanup_retry_ms = 1000;             // retry after a failed file check (step 7)
  int cleanup_max_attempts = 10;           // then NEEDS_ATTENTION (still retried)
  // Background cleanup (A, B): file-check poll interval in real time; 0 = off (default;
  // tests call PollFileChecks), serve and fl_bench set 1000 (spec: once per second).
  int filecheck_poll_ms = 0;
  // Audit log directory (spec section 8, ADR-15): <log_dir>/log and <log_dir>/checkpoint.
  // Must be outside the database directory. Empty = no audit log (unit tests only; the
  // CLI and fl_bench always pass --log).
  std::string log_dir;
  // The cleanup scheduler starts paused (jobs queue, none starts) until
  // SetCleanupPaused(false). The CLI's --hold-cleanup and serve's cleanup_pause (ADR-19).
  bool cleanup_start_paused = false;
};

// describe_subject result (ADR-19): what a console needs to draw a subject. Read-only.
struct SubjectInfo {
  keys::Token token{};
  struct Record {
    std::uint64_t record_id = 0;
    Day retention_until = 0;
    std::uint8_t policy_class = 0;
  };
  std::vector<Record> records;                            // R entries, record_id order
  std::vector<std::pair<std::int64_t, values::HoldValue>> holds;  // H entries, hold_id order
};

// Counters of the cleanup scheduler (tests T19/T20, fl_bench statistics).
struct CleanupStats {
  std::uint64_t jobs_started = 0;       // one per subject job (a merged group counts each job)
  std::uint64_t groups_started = 0;     // one per flush + compaction run
  std::uint64_t merged_groups = 0;      // runs that compacted two or more jobs as one span
  std::uint64_t compact_range_calls = 0;
  std::uint64_t escalated_compactions = 0;  // whole-file CompactRange after a range-deletion hit (ADR-23)
  std::uint64_t checks_passed = 0;
  std::uint64_t checks_failed = 0;
  std::uint64_t deadline_missed = 0;
  std::int64_t last_lateness_us = 0;    // pass time minus deadline of the last miss
  int max_running = 0;                  // most groups running at once
  std::vector<std::int64_t> start_order;  // request_ids in the order their jobs started
  std::vector<std::vector<std::int64_t>> merged;  // request_ids of each merged group
};

// request_erasure's optional stop (ADR-1): kBlock halts the sequence after ACCESS_BLOCKED
// until resume_erasure.
enum class StopAfter { kNone, kBlock };

// erasure_status result: the Q entry as stored.
struct ErasureStatus {
  std::int64_t request_id = 0;
  values::RequestValue q;
  // Paused by stop_after=block at ACCESS_BLOCKED (ADR-1).
  bool paused() const { return q.stop_after_block && q.state == values::RequestState::kAccessBlocked; }
  // e.g. "request 1804636800000003 POSTPONED RETENTION_ACTIVE(record=..., until=2027-06-30)
  //       recheck_day=2027-06-30 attempt=0"
  std::string ToString() const;
};

class Store {
 public:
  // Opens (or creates) the database at `path`. `clock` gives today for read_current;
  // `tx` gives commit times. Both must outlive the store. codec defaults to PlaintextCodec.
  // Raises `tx` above every transaction time already stored (D3 after a restart, ADR-9).
  static Result<std::unique_ptr<Store>> Open(const std::string& path, bool create_if_missing,
                                             const Clock& clock, TxTimeSource& tx,
                                             std::unique_ptr<PayloadCodec> codec = nullptr,
                                             StoreOptions options = {});
  Status Close();  // stops the erasure threads, then closes RocksDB
  ~Store();

  // ---- writes (spec section 3) ----
  Result<std::uint64_t> insert_record(const std::string& external_id, Day valid_from,
                                      const std::string& payload, Day retention_until,
                                      std::uint8_t policy_class);
  Result<std::vector<std::uint64_t>> correct(const std::string& external_id,
                                             std::uint64_t record_id, Day valid_from,
                                             Day valid_to, const std::string& payload);

  // ---- retention and holds (spec sections 3 and 5, ADR-10) ----
  // Updates the record's R entry (policy_class kept). One commit, one T (not stored, ADR-10
  // item 3). NOT_FOUND for an unknown subject or record, SUBJECT_ERASING when blocked.
  Status set_retention(const std::string& external_id, std::uint64_t record_id, Day retention_until);
  // Writes an active H entry; returns hold_id = the commit's T. record_id must be 0 for
  // SUBJECT scope and an existing record for RECORD scope (else NOT_FOUND).
  Result<std::int64_t> place_hold(const std::string& external_id, values::HoldScope scope,
                                  std::uint64_t record_id);
  // Sets released_at = the commit's T. NOT_FOUND for an unknown or already released hold.
  Status release_hold(std::int64_t hold_id);

  // Spec section 5 for the whole subject, from its R and H entries read under the
  // subject's exclusive lock, at the Clock's today. Writes nothing (ADR-10 item 1).
  // NOT_FOUND for an unknown subject, SUBJECT_ERASING when blocked.
  Result<Eligibility> EvaluateEligibility(const std::string& external_id) const;

  // The token an external ID maps to (tools: the replayer's subject_ref, tests).
  Result<keys::Token> TokenOf(const std::string& external_id) const {
    return ResolveSubject(rocksdb::ReadOptions(), external_id);
  }

  // ---- erasure (spec sections 3 and 6, ADR-1, ADR-11) ----
  // Step 1: persists a REQUESTED Q entry (synchronous write) and queues it for the worker.
  // request_id = the commit's T. NOT_FOUND for an unknown subject; an open request (not
  // COMPLETED, not CANCELLED) for the subject returns its existing request_id.
  Result<std::int64_t> request_erasure(const std::string& external_id, StopAfter stop_after = StopAfter::kNone);
  // Only a POSTPONED request: -> CANCELLED. NOT_CANCELLABLE otherwise, NOT_FOUND if unknown.
  Status cancel_erasure(std::int64_t request_id);
  // ADR-11 item 3: clears stop_after (synchronous write) and queues the next step; OK and
  // nothing written when stop_after is not set; NOT_FOUND if unknown.
  Status resume_erasure(std::int64_t request_id);
  Result<ErasureStatus> erasure_status(std::int64_t request_id) const;
  // X and M entries of a token (spec section 3): ERASED (from ACCESS_BLOCKED on), ACTIVE
  // (subject exists, no X entry) or NOT_FOUND.
  Result<TokenStatus> status_by_token(const keys::Token& token) const;
  // Every Q entry in request_id order (tests, later CLI/UI).
  Result<std::vector<ErasureStatus>> ListErasureRequests() const;
  // advance_clock (spec section 3): moves the simulated clock and rechecks postponed
  // requests. Returns the new day.
  Result<Day> advance_clock(SimClock& clock, std::int32_t days);
  // Tells the recheck timer that the clock changed (callers that move the clock directly).
  void NotifyClockChanged() const;
  // Blocks until the erasure worker has nothing runnable: queue empty, no step running, no
  // retry pending, and no due recheck. Paused requests do not count. Returns at once if the
  // worker was stopped by a test failpoint (FailpointThrow = simulated crash).
  void WaitForErasureIdle() const;
  // True after a FailpointThrow stopped the erasure worker (tests simulate a crash with it).
  bool ErasureWorkerCrashed() const;
  // Cleanup scheduler (C, D). WaitForErasureIdle also waits until no cleanup job is
  // queued, running or waiting for a retry (paused scheduler: until none is running).
  CleanupStats cleanup_stats() const;
  // inspect_files (spec section 3): the file check of section 7 for a token, no state
  // change. Uses the external ID if this process still knows it (D22).
  FileCheckResult inspect_files(const keys::Token& token) const;
  // Background cleanup (A, B): one poll round now, the same as one tick of the poller.
  // Returns the number of requests that reached COMPLETED.
  int PollFileChecks();
  // Test hook: a paused scheduler queues jobs but starts none (T19, T20).
  void SetCleanupPaused(bool paused);
  // verify_log (spec section 8): NOT_FOUND if the store has no audit log.
  Result<VerifyResult> verify_log() const;
  const AuditLog* audit_log() const { return audit_.get(); }
  // Last file-check result of a request's cleanup job, if one ran in this process.
  std::optional<FileCheckResult> last_file_check(std::int64_t request_id) const;

  // ---- statistics (Evaluation sections 4-5, ADR-18) ----
  // steady_clock microseconds (since the steady clock's epoch) at which each state commit of
  // a request returned, first occurrence per state; memory only, this process only.
  std::map<values::RequestState, std::int64_t> erasure_milestones(std::int64_t request_id) const;
  // Logical bytes written: encoded version key + plaintext payload of every successful
  // insert_record and correct (the caller's new version only, not the split remainders).
  std::uint64_t logical_bytes_written() const { return logical_bytes_.load(); }
  // The engine statistics JSON (one object, keys sorted): RocksDB tickers, per-CF LSM
  // shape, files in the DB directory by type, cleanup stats, logical bytes, audit errors.
  std::string StatisticsJson() const;

#ifdef FL_FAILPOINTS
  // TEST ONLY (compiled with FL_FAILPOINTS, never in Release builds): writes the subject's
  // X entry under its exclusive lock, standing in for erasure step 3 until Prompt 7.
  Status TestOnlyWriteBlockedEntry(const std::string& external_id, std::int64_t request_id,
                                   values::RequestState state);
#endif

  // ---- reads (spec section 3, ADR-5 item 2) ----
  Result<Version> read_current(const std::string& external_id, std::uint64_t record_id) const;
  Result<Version> read_valid_at(const std::string& external_id, std::uint64_t record_id,
                                Day v) const;
  Result<std::vector<Version>> read_known_at(const std::string& external_id,
                                             std::uint64_t record_id, TxTime k) const;
  Result<std::vector<Version>> read_bitemporal(const std::string& external_id,
                                               std::uint64_t record_id, Day v, TxTime k) const;
  Result<std::vector<Version>> history(const std::string& external_id,
                                       std::uint64_t record_id) const;

  // The subject's token, records (with retention) and holds, under the shared subject lock
  // and one snapshot. NOT_FOUND for an unknown subject, ERASED from ACCESS_BLOCKED on.
  Result<SubjectInfo> describe_subject(const std::string& external_id) const;

  // ---- inspection for tests and checkers (one snapshot) ----
  struct SubjectDump {
    std::string external_id;  // from the E key
    keys::Token token{};
    values::SubjectValue s;                                    // the S entry
    std::set<std::pair<std::uint64_t, std::uint64_t>> v_keys;  // (record_id, version_id) of V entries
    std::map<std::uint64_t, values::RetentionValue> retention;  // R entries by record_id
    std::map<std::uint64_t, std::vector<Version>> records;      // versions CF, by record_id
    std::map<std::int64_t, values::HoldValue> holds;            // H entries by hold_id
    std::optional<values::BlockedValue> blocked;                // the X entry, if any
  };
  Result<std::vector<SubjectDump>> DumpAll() const;

  // The highest transaction time stored anywhere (ADR-9 item 1): versions tx_start and
  // finite tx_end, S created_tx. kNoTxTime for an empty database. Later phases add every
  // transaction time they store (M erased_at, later). Covers hold_id/placed_at/released_at,
  // the X request_id, and every Q request_id and Q timestamp (ADR-11 item 1).
  Result<TxTime> ScanMaxTxTime() const;

  Db& db() { return *db_; }
  // The Key Manager when encryption is on, else nullptr.
  KeyManager* key_manager() const { return keys_.get(); }
  const StoreOptions& options() const { return options_; }

 private:
  enum class Access { kRead, kWrite };

  Store() = default;

  // The erasure check (spec section 3): reads the X entry through `ro` (the read's
  // snapshot, or the latest state under a write's exclusive lock). With an X entry,
  // kRead -> ERASED and kWrite -> SUBJECT_ERASING. OK when there is none, or when token
  // is empty (an insert that creates a new subject).
  Status check_subject_state(const rocksdb::ReadOptions& ro, const std::string& external_id,
                             const std::optional<keys::Token>& token, Access access) const;
  // Runs fn(token) with the subject's stripe held in `mode`, after confirming the
  // external ID still maps to that token under the lock (ADR-8 item 5).
  template <typename R, typename Fn>
  R WithSubjectLock(const std::string& external_id, LockManager::Mode mode, Fn&& fn) const;
  // The record's R entry; NOT_FOUND "unknown record" if absent.
  Result<values::RetentionValue> ReadRetention(const rocksdb::ReadOptions& ro, const keys::Token& token,
                                               std::uint64_t record_id) const;

  Result<keys::Token> ResolveSubject(const rocksdb::ReadOptions& ro,
                                     const std::string& external_id) const;
  struct StoredVersion {
    Version version;              // payload is plaintext
    values::VersionValue value;   // as stored (sealed payload)
  };
  // correct() after the subject lock is held and the token confirmed (spec section 4).
  Result<std::vector<std::uint64_t>> CorrectLocked(const std::string& external_id,
                                                   const keys::Token& token,
                                                   std::uint64_t record_id, Day valid_from,
                                                   Day valid_to, const std::string& payload);
  // All versions of one record in version_id order; NOT_FOUND "unknown record" if none.
  Result<std::vector<StoredVersion>> ReadRecord(const rocksdb::ReadOptions& ro,
                                                const keys::Token& token,
                                                std::uint64_t record_id) const;
  // Resolves the subject, takes its stripe shared, then reads the record under one
  // snapshot taken while holding the lock.
  Result<std::vector<Version>> ReadForQuery(const std::string& external_id,
                                            std::uint64_t record_id) const;
  Result<keys::Token> NewToken(const rocksdb::ReadOptions& ro) const;
  // Eligibility from the subject's R and H entries (caller holds the exclusive lock).
  Result<Eligibility> EligibilityLocked(const rocksdb::ReadOptions& ro, const keys::Token& token) const;

  // ---- erasure machinery (erasure.cpp) ----
  Result<values::RequestValue> ReadRequest(std::int64_t request_id) const;
  // One synchronous WriteBatch under the commit mutex with a fresh T: sets q.updated_at = T,
  // calls stamp(T) (per-state timestamps), puts the Q entry and, if write_x, the X entry
  // {request_id, q.state}. request_id 0 means "use T" (step 1). Caller holds the subject
  // lock. Returns T.
  // extra(T, batch) may add more entries to the same batch (step 5's tombstone).
  Result<TxTime> CommitRequest(std::int64_t request_id, values::RequestValue& q, bool write_x,
                               const std::function<void(TxTime)>& stamp,
                               const std::function<Status(TxTime, rocksdb::WriteBatch&)>& extra = nullptr,
                               std::uint64_t* seq_out = nullptr);  // the batch's last sequence number
  Status RecoverErasures();             // on Open: rebuild the index, run step 3 where due
  void StartErasureThreads();
  void StopErasureThreads();
  void WorkerLoop();
  void TimerLoop();
  // Runs the request's next steps, each under the locks it needs, until it rests
  // (postponed, paused, CLEANUP_PENDING or done). Steps 2-5.
  Status RunRequest(std::int64_t request_id);
  Status RunOneStep(std::int64_t request_id, bool* progressed);
  Status Step2Locked(std::int64_t request_id, values::RequestValue q);
  Status Step3Locked(std::int64_t request_id, values::RequestValue q);
  Status Step4Locked(std::int64_t request_id, values::RequestValue q);
  Status Step5(std::int64_t request_id, const keys::Token& token);
  void RecordStepError(std::int64_t request_id);
  void Enqueue(std::int64_t request_id) const;
  // Recheck trigger (spec section 5): queues the subject's POSTPONED request, if any.
  void RecheckSubject(const keys::Token& token) const;
  // "The engine tests that day on every operation": wakes the timer when a recheck is due.
  void NoteOperation() const;
  // Queues every POSTPONED request with recheck_day <= today. Caller holds er_->mu.
  void CollectDueLocked() const;
  void UpdateMinRecheckLocked() const;
  std::int64_t RealTimeUs() const;
  // Appends an audit event after its durable write (no-op without a log). An append
  // failure is recorded in audit_errors_; recovery appends missing events on open.
  void Emit(EventType type, std::int64_t request_id, const keys::Token& token,
            json::Value::Object details = {}) const;
  // Spec section 8 crash rule: events implied by stored states but missing from the log
  // are appended with recovered = true (on open, before steps resume).
  Status RecoverAuditEvents();
  // Cleanup scheduler (cleanup.cpp).
  struct CleanupJob {
    std::int64_t request_id = 0;
    keys::Token token{};
    std::optional<std::string> external_id;  // memory only (D22)
    std::int64_t deadline = 0;               // real us (D13)
    TxTime authorized_at = 0;
    std::uint64_t snapshot_floor = 0;        // sequence number of the block commit (ADR-17)
  };
  void EnqueueCleanup(CleanupJob job) const;
  void StartCleanupThreads();
  void StopCleanupThreads();
  void CleanupLoop();
  // Runs one group (one job, or a merged group): flush, compaction, file check per job.
  // Returns the jobs whose check failed (to retry).
  std::vector<CleanupJob> RunCleanupGroup(const std::vector<CleanupJob>& group, bool merged);
  bool CompleteOrFail(const CleanupJob& job, bool count_failure = true);
  void PollerLoop();
  void WaitForCleanupIdle() const;

  const Clock* clock_ = nullptr;
  TxTimeSource* tx_ = nullptr;
  std::unique_ptr<KeyManager> keys_;  // declared before codec_: the codec refers to it
  std::unique_ptr<PayloadCodec> codec_;
  StoreOptions options_;
  std::unique_ptr<Db> db_;
  std::unique_ptr<AuditLog> audit_;
  std::uint64_t open_seq_ = 0;  // latest sequence number at open: older snapshots cannot exist
  mutable std::atomic<std::uint64_t> audit_errors_{0};
  std::atomic<std::uint64_t> logical_bytes_{0};

  // Every lock of the store (lock_manager.h has the lock order).
  mutable LockManager locks_;

  // Erasure worker and recheck timer state. er_->mu is a leaf lock: it is never held
  // while taking any LockManager lock (it may be taken while holding one).
  struct ErasureRuntime {
    std::mutex mu;
    std::condition_variable work_cv;   // worker: queue/delayed/stop changed
    std::condition_variable idle_cv;   // WaitForErasureIdle
    std::condition_variable timer_cv;  // timer: kick/stop
    std::set<std::int64_t> queue;      // runnable request_ids, request order (spec 6)
    std::map<std::int64_t, std::chrono::steady_clock::time_point> delayed;  // retry after an error
    std::map<keys::Token, std::int64_t> open_by_token;  // open request of each subject
    std::map<std::int64_t, std::pair<keys::Token, Day>> postponed;  // request -> (token, recheck_day)
    // External IDs read from S at step 5, kept in memory only for the cleanup job (D22).
    std::map<std::int64_t, std::string> external_ids;
    // Sequence number of each request's block commit (step 3), memory only (ADR-17).
    std::map<std::int64_t, std::uint64_t> block_seq;
    // steady_clock us of each state commit (ADR-18).
    std::map<std::int64_t, std::map<values::RequestState, std::int64_t>> milestones;
    bool busy = false, stop = false, dead = false, timer_kick = false;
    std::thread worker, timer;
  };
  std::unique_ptr<ErasureRuntime> er_;
  // Cleanup scheduler state; cr_->mu is a leaf lock like er_->mu.
  struct CleanupRuntime {
    std::mutex mu;
    std::condition_variable work_cv, idle_cv;
    // EDF order: (deadline, authorized_at, request_id) -> job (spec section 7).
    std::map<std::tuple<std::int64_t, TxTime, std::int64_t>, CleanupJob> queue;
    std::map<std::int64_t, std::pair<std::chrono::steady_clock::time_point, CleanupJob>> delayed;
    std::map<std::int64_t, FileCheckResult> last_check;
    std::set<std::int64_t> poll_started;  // A/B: CLEANUP_STARTED written
    std::mutex poll_mu;                   // one poll round at a time
    int running = 0;
    bool paused = false, stop = false;
    CleanupStats stats;
    std::vector<std::thread> workers;
  };
  std::unique_ptr<CleanupRuntime> cr_;
  mutable std::atomic<Day> min_recheck_day_{kOpenValidEnd};
};

template <typename R, typename Fn>
R Store::WithSubjectLock(const std::string& external_id, LockManager::Mode mode, Fn&& fn) const {
  const rocksdb::ReadOptions ro;
  for (int attempt = 0; attempt < 8; ++attempt) {
    auto before = ResolveSubject(ro, external_id);
    if (!before.ok()) return before.status();
    LockManager::SubjectGuard subject_lock(locks_, before.value(), mode);
    auto token = ResolveSubject(ro, external_id);
    if (!token.ok()) return token.status();
    if (token.value() == before.value()) return fn(token.value());
  }
  return Status::Error("subject mapping changed; retries exhausted");
}

}  // namespace forgetlsm
