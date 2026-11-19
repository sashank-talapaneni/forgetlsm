// Erasure request persistence, steps 1-3, postponement and recheck, stop_after/resume
// and recovery (spec sections 5, 6 and 9; ADR-1; ADR-11). Members of Store (store.h).
//
// Threads: request_erasure (step 1) runs in the caller. One erasure worker runs steps 2-5
// for queued requests in request order. One recheck-timer thread queues
// POSTPONED requests whose recheck_day has come; it is woken by operations, never by
// sleeping on the simulated clock (ADR-11 item 4).
//
// Every state write is one synchronous WriteBatch (durable_write) with its own transaction
// time T, under the subject's exclusive lock and the commit mutex (lock order ADR-8).
// er_->mu is a leaf lock: taken briefly, never held while taking a LockManager lock.
//
// Failpoints (context = request_id; FailpointThrow = simulated crash, the worker stops):
//   erasure.step1.before_write / after_write   request_erasure, caller thread
//   erasure.step2.before_write / after_write   POSTPONED or AUTHORIZED write
//   erasure.step3.before_write / after_write   X entry + ACCESS_BLOCKED write
//   erasure.step4.before_write / after_remove / after_write   key removal, KEY_REMOVED write
//   erasure.step5.before_write / after_write   tombstone batch + M marker, CLEANUP_PENDING
#include <rocksdb/write_batch.h>

#include <algorithm>
#include <chrono>

#include "engine/failpoint.h"
#include "engine/store.h"

namespace forgetlsm {

namespace {

using values::RequestState;
using values::RequestValue;

bool IsOpen(RequestState s) { return s != RequestState::kCompleted && s != RequestState::kCancelled; }

std::vector<values::RequestBlocker> ToStored(const std::vector<Blocker>& reasons) {
  std::vector<values::RequestBlocker> out;
  for (const Blocker& b : reasons) {
    values::RequestBlocker r;
    if (b.kind == Blocker::Kind::kRetentionActive) {
      r.kind = 0;
      r.record_id = b.record_id;
      r.retention_until = b.retention_until;
    } else {
      r.kind = 1;
      r.record_id = b.record_id;
      r.hold_id = b.hold_id;
      r.scope = static_cast<std::uint8_t>(b.scope);
    }
    out.push_back(r);
  }
  return out;
}

json::Value::Object PostponedDetails(const RequestValue& v) {
  std::int64_t retention = 0, hold = 0;
  for (const values::RequestBlocker& b : v.blockers) (b.kind == 0 ? retention : hold) += 1;
  return {{"HOLD_ACTIVE", JInt(hold)},
          {"RETENTION_ACTIVE", JInt(retention)},
          {"recheck_day", v.recheck_day == kOpenValidEnd ? json::Value::Null() : JStr(FormatDay(v.recheck_day))}};
}

std::string TxText(TxTime t) { return t == kNoTxTime ? "-" : std::to_string(t); }

}  // namespace

std::string ErasureStatus::ToString() const {
  std::string out = "request " + std::to_string(request_id) + " " + values::RequestStateName(q.state);
  for (const values::RequestBlocker& b : q.blockers) {
    if (b.kind == 0) {
      out += " RETENTION_ACTIVE(record=" + std::to_string(b.record_id) + ", until=" + FormatDay(b.retention_until) + ")";
    } else {
      const auto scope = static_cast<values::HoldScope>(b.scope);
      out += " HOLD_ACTIVE(hold=" + std::to_string(b.hold_id) + ", scope=" + values::HoldScopeName(scope) +
             (scope == values::HoldScope::kRecord ? ", record=" + std::to_string(b.record_id) : "") + ")";
    }
  }
  if (q.recheck_day != kOpenValidEnd) out += " recheck_day=" + FormatDay(q.recheck_day);
  if (q.stop_after_block) out += paused() ? " PAUSED(stop_after=block)" : " stop_after=block";
  if (q.needs_attention) out += " NEEDS_ATTENTION";
  if (q.last_error != 0) out += " last_error=IO_ERROR";
  out += " attempt=" + std::to_string(q.attempt);
  out += " requested_at=" + TxText(q.requested_at) + " postponed_at=" + TxText(q.postponed_at) +
         " authorized_at=" + TxText(q.authorized_at) + " blocked_at=" + TxText(q.blocked_at);
  if (q.cancelled_at != kNoTxTime) out += " cancelled_at=" + TxText(q.cancelled_at);
  return out;
}

std::int64_t Store::RealTimeUs() const {
  if (options_.real_time_us) return options_.real_time_us();
  return std::chrono::duration_cast<std::chrono::microseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

Result<RequestValue> Store::ReadRequest(std::int64_t request_id) const {
  auto qkey = keys::Encode(keys::RequestKey{request_id});
  if (!qkey.ok()) return Status::NotFound("unknown request");
  std::string raw;
  rocksdb::Status s = db_->raw()->Get(rocksdb::ReadOptions(), db_->policy_state(), qkey.value(), &raw);
  if (s.IsNotFound()) return Status::NotFound("unknown request");
  if (!s.ok()) return FromRocks(s, "read Q entry");
  return values::DecodeRequestValue(raw);
}

Result<TxTime> Store::CommitRequest(std::int64_t request_id, RequestValue& q, bool write_x,
                                    const std::function<void(TxTime)>& stamp,
                                    const std::function<Status(TxTime, rocksdb::WriteBatch&)>& extra,
                                    std::uint64_t* seq_out) {
  std::optional<std::string> xkey;
  if (write_x) {
    auto k = keys::Encode(keys::BlockedKey{q.token});
    if (!k.ok()) return k.status();
    xkey = k.value();
  }
  LockManager::CommitGuard commit(locks_);
  const TxTime t = tx_->next();
  const std::int64_t id = request_id == 0 ? t : request_id;  // step 1: request_id = T (spec 2)
  auto qkey = keys::Encode(keys::RequestKey{id});
  if (!qkey.ok()) return qkey.status();
  q.updated_at = t;
  if (stamp) stamp(t);
  rocksdb::WriteBatch batch;
  batch.Put(db_->policy_state(), qkey.value(), values::Encode(q));
  if (xkey) {
    batch.Put(db_->policy_state(), *xkey, values::Encode(values::BlockedValue{id, q.state}));
  }
  if (extra) {
    Status st = extra(t, batch);
    if (!st.ok()) return st;
  }
  rocksdb::Status s = db_->raw()->Write(db_->durable_write(), &batch);  // erasure state: sync
  if (!s.ok()) return FromRocks(s, "erasure state write");
  // Every write goes through the commit mutex, so the latest sequence number is this batch's.
  if (seq_out) *seq_out = db_->raw()->GetLatestSequenceNumber();
  const std::int64_t now_us = std::chrono::duration_cast<std::chrono::microseconds>(
                                  std::chrono::steady_clock::now().time_since_epoch()).count();
  {
    std::lock_guard<std::mutex> g(er_->mu);
    er_->milestones[id].emplace(q.state, now_us);  // first occurrence per state
  }
  return t;
}

// ------------------------------------------------------------------ step 1 ----

Result<std::int64_t> Store::request_erasure(const std::string& external_id, StopAfter stop_after) {
  NoteOperation();
  return WithSubjectLock<Result<std::int64_t>>(
      external_id, LockManager::Mode::kExclusive, [&](const keys::Token& token) -> Result<std::int64_t> {
        {
          std::lock_guard<std::mutex> g(er_->mu);
          auto it = er_->open_by_token.find(token);
          if (it != er_->open_by_token.end()) return it->second;  // spec 3: the existing request_id
        }
        FL_FAILPOINT("erasure.step1.before_write", 0);
        RequestValue q;
        q.token = token;
        q.state = RequestState::kRequested;
        q.stop_after_block = stop_after == StopAfter::kBlock;
        auto committed = CommitRequest(0, q, false, [&](TxTime t) { q.requested_at = t; });
        if (!committed.ok()) return committed.status();
        const TxTime t = committed.value();
        Emit(EventType::kErasureRequested, t, token);
        FL_FAILPOINT("erasure.step1.after_write", t);
        Enqueue(t);
        {
          std::lock_guard<std::mutex> g(er_->mu);
          er_->open_by_token[token] = t;
        }
        return t;
      });
}

// ---------------------------------------------------------- cancel, resume ----

Status Store::cancel_erasure(std::int64_t request_id) {
  NoteOperation();
  auto first = ReadRequest(request_id);
  if (!first.ok()) return first.status();
  LockManager::SubjectGuard lock(locks_, first.value().token, LockManager::Mode::kExclusive);
  auto q = ReadRequest(request_id);  // again, under the lock
  if (!q.ok()) return q.status();
  RequestValue v = q.value();
  if (v.state != RequestState::kPostponed) {
    return Status::NotCancellable(std::string("request is ") + values::RequestStateName(v.state));
  }
  v.state = RequestState::kCancelled;
  v.last_error = 0;
  auto t = CommitRequest(request_id, v, false, [&](TxTime at) { v.cancelled_at = at; });
  if (!t.ok()) return t.status();
  Emit(EventType::kErasureCancelled, request_id, v.token);
  std::lock_guard<std::mutex> g(er_->mu);
  er_->postponed.erase(request_id);
  er_->queue.erase(request_id);
  er_->delayed.erase(request_id);
  auto it = er_->open_by_token.find(v.token);
  if (it != er_->open_by_token.end() && it->second == request_id) er_->open_by_token.erase(it);
  UpdateMinRecheckLocked();
  er_->idle_cv.notify_all();
  return Status::Ok();
}

Status Store::resume_erasure(std::int64_t request_id) {
  NoteOperation();
  auto first = ReadRequest(request_id);
  if (!first.ok()) return first.status();
  if (!first.value().stop_after_block) return Status::Ok();  // ADR-11 item 3: nothing to do
  LockManager::SubjectGuard lock(locks_, first.value().token, LockManager::Mode::kExclusive);
  auto q = ReadRequest(request_id);
  if (!q.ok()) return q.status();
  RequestValue v = q.value();
  if (!v.stop_after_block) return Status::Ok();
  v.stop_after_block = false;
  auto t = CommitRequest(request_id, v, false, nullptr);
  if (!t.ok()) return t.status();
  if (IsOpen(v.state)) Enqueue(request_id);
  return Status::Ok();
}

Result<ErasureStatus> Store::erasure_status(std::int64_t request_id) const {
  NoteOperation();
  auto q = ReadRequest(request_id);
  if (!q.ok()) return q.status();
  return ErasureStatus{request_id, q.value()};
}

Result<std::vector<ErasureStatus>> Store::ListErasureRequests() const {
  const keys::KeyRange range = keys::AllRequestRange();
  rocksdb::ReadOptions ro;
  rocksdb::Slice upper(range.end);
  ro.iterate_upper_bound = &upper;
  std::unique_ptr<rocksdb::Iterator> it(db_->raw()->NewIterator(ro, db_->policy_state()));
  std::vector<ErasureStatus> out;
  for (it->Seek(range.start); it->Valid(); it->Next()) {
    auto k = keys::DecodeRequestKey(std::string_view(it->key().data(), it->key().size()));
    if (!k.ok()) return Status::Error("Q key: " + k.status().ToString());
    auto v = values::DecodeRequestValue(std::string_view(it->value().data(), it->value().size()));
    if (!v.ok()) return Status::Error("Q value: " + v.status().ToString());
    out.push_back({k.value().request_id, v.value()});
  }
  if (!it->status().ok()) return FromRocks(it->status(), "scan Q entries");
  return out;
}

// ------------------------------------------------------------- steps 2, 3 ----

Status Store::RunRequest(std::int64_t request_id) {
  for (int guard = 0; guard < 16; ++guard) {
    bool progressed = false;
    Status st = RunOneStep(request_id, &progressed);
    if (!st.ok()) {
      RecordStepError(request_id);
      return st;
    }
    if (!progressed) return Status::Ok();
  }
  return Status::Ok();
}

Status Store::RunOneStep(std::int64_t request_id, bool* progressed) {
  *progressed = false;
  auto first = ReadRequest(request_id);
  if (!first.ok()) return first.status();
  const RequestState before = first.value().state;
  const keys::Token token = first.value().token;
  Status st;
  switch (before) {
    case RequestState::kRequested:
    case RequestState::kPostponed:
    case RequestState::kAuthorized: {
      // Steps 2 and 3 in one exclusive-lock hold (spec section 5, atomic authorization).
      LockManager::SubjectGuard lock(locks_, token, LockManager::Mode::kExclusive);
      auto q = ReadRequest(request_id);  // again, under the lock (cancel may have run)
      if (!q.ok()) return q.status();
      if (q.value().state == RequestState::kAuthorized) {
        st = Step3Locked(request_id, q.value());
      } else if (q.value().state == RequestState::kRequested || q.value().state == RequestState::kPostponed) {
        st = Step2Locked(request_id, q.value());
      }
      break;
    }
    case RequestState::kAccessBlocked: {
      if (first.value().stop_after_block) return Status::Ok();  // paused (ADR-1)
      LockManager::SubjectGuard lock(locks_, token, LockManager::Mode::kExclusive);
      auto q = ReadRequest(request_id);
      if (!q.ok()) return q.status();
      if (q.value().state != RequestState::kAccessBlocked || q.value().stop_after_block) return Status::Ok();
      st = Step4Locked(request_id, q.value());
      break;
    }
    case RequestState::kKeyRemoved:
      st = Step5(request_id, token);
      break;
    default:
      // CLEANUP_PENDING: the cleanup scheduler or poller (Prompts 10-12). CANCELLED and
      // COMPLETED: nothing to do.
      return Status::Ok();
  }
  if (!st.ok()) return st;
  auto after = ReadRequest(request_id);
  if (!after.ok()) return after.status();
  *progressed = after.value().state != before;
  return Status::Ok();
}

void Store::RecordStepError(std::int64_t request_id) {
  // Spec section 6: record last_error (best effort) and retry the same step later.
  auto first = ReadRequest(request_id);
  if (!first.ok() || first.value().last_error != 0) return;
  LockManager::SubjectGuard lock(locks_, first.value().token, LockManager::Mode::kExclusive);
  auto again = ReadRequest(request_id);
  if (!again.ok() || again.value().last_error != 0) return;
  RequestValue v = again.value();
  v.last_error = 1;
  (void)CommitRequest(request_id, v, false, nullptr);
}

Status Store::Step2Locked(std::int64_t request_id, RequestValue q) {
  auto e = EligibilityLocked(rocksdb::ReadOptions(), q.token);
  if (!e.ok()) return e.status();
  if (!e.value().eligible) {
    auto blockers = ToStored(e.value().reasons);
    const Day recheck = e.value().recheck_day ? *e.value().recheck_day : kOpenValidEnd;
    const bool unchanged = q.state == RequestState::kPostponed && q.blockers == blockers &&
                           q.recheck_day == recheck && q.last_error == 0;
    if (!unchanged) {
      FL_FAILPOINT("erasure.step2.before_write", request_id);
      RequestValue v = q;
      v.state = RequestState::kPostponed;
      v.blockers = std::move(blockers);
      v.recheck_day = recheck;
      v.last_error = 0;
      // postponed_at = T of the FIRST postponement; a later reason change keeps it
      // (its T is in updated_at, ADR-11 item 1).
      const bool first = v.postponed_at == kNoTxTime;
      auto t = CommitRequest(request_id, v, false, [&](TxTime at) {
        if (first) v.postponed_at = at;
      });
      if (!t.ok()) return t.status();
      Emit(EventType::kErasurePostponed, request_id, v.token, PostponedDetails(v));
      FL_FAILPOINT("erasure.step2.after_write", request_id);
    }
    std::lock_guard<std::mutex> g(er_->mu);
    er_->postponed[request_id] = {q.token, recheck};
    UpdateMinRecheckLocked();
    return Status::Ok();
  }
  // Eligible: AUTHORIZED with authorized_at = T and deadline = real time + D_cleanup (D13).
  FL_FAILPOINT("erasure.step2.before_write", request_id);
  RequestValue v = q;
  v.state = RequestState::kAuthorized;
  v.deadline = RealTimeUs() + options_.cleanup_deadline_us;
  v.last_error = 0;
  auto t = CommitRequest(request_id, v, false, [&](TxTime at) { v.authorized_at = at; });
  if (!t.ok()) return t.status();
  Emit(EventType::kErasureAuthorized, request_id, v.token, {{"deadline", JInt(v.deadline)}});
  {
    std::lock_guard<std::mutex> g(er_->mu);
    er_->postponed.erase(request_id);
    UpdateMinRecheckLocked();
  }
  FL_FAILPOINT("erasure.step2.after_write", request_id);
  // Step 3 in the same lock hold.
  return Step3Locked(request_id, v);
}

Status Store::Step3Locked(std::int64_t request_id, RequestValue q) {
  FL_FAILPOINT("erasure.step3.before_write", request_id);
  // One synchronous WriteBatch: the X entry and the new Q state; the postponement reason
  // is cleared (spec section 6 step 3).
  q.state = RequestState::kAccessBlocked;
  q.blockers.clear();
  q.recheck_day = kOpenValidEnd;
  q.last_error = 0;
  std::uint64_t seq = 0;
  auto t = CommitRequest(request_id, q, true, [&](TxTime at) { q.blocked_at = at; }, nullptr, &seq);
  if (!t.ok()) return t.status();
  {
    std::lock_guard<std::mutex> g(er_->mu);
    er_->block_seq[request_id] = seq;
  }
  // Drop the subject from the key cache (zeroed); there is no plaintext cache.
  if (keys_) keys_->Drop(q.token);
  Emit(EventType::kAccessBlocked, request_id, q.token);
  FL_FAILPOINT("erasure.step3.after_write", request_id);
  return Status::Ok();
}

Status Store::Step4Locked(std::int64_t request_id, RequestValue q) {
  FL_FAILPOINT("erasure.step4.before_write", request_id);
  // D9 removal (zeros, fsync, unlink, fsync dir); a missing file counts as success. In
  // configurations A and C there is no key: the state is recorded as skipped (the audit
  // event says KEY_REMOVAL_SKIPPED; the Q state is KEY_REMOVED either way, ADR-13).
  if (keys_) {
    Status st = keys_->Remove(q.token);
    if (!st.ok()) return st;
  }
  FL_FAILPOINT("erasure.step4.after_remove", request_id);
  q.state = RequestState::kKeyRemoved;
  q.last_error = 0;
  auto t = CommitRequest(request_id, q, true, [&](TxTime at) { q.key_removed_at = at; });
  if (!t.ok()) return t.status();
  Emit(keys_ ? EventType::kKeyRemoved : EventType::kKeyRemovalSkipped, request_id, q.token);
  FL_FAILPOINT("erasure.step4.after_write", request_id);
  return Status::Ok();
}

Status Store::Step5(std::int64_t request_id, const keys::Token& token) {
  // external_id is read from S first (spec section 6 step 5); then the locks in order
  // external-ID stripe -> subject stripe, so no insert of that external ID interleaves.
  auto skey = keys::Encode(keys::SubjectKey{token});
  if (!skey.ok()) return skey.status();
  std::string raw;
  rocksdb::Status rs = db_->raw()->Get(rocksdb::ReadOptions(), db_->subject_index(), skey.value(), &raw);
  if (!rs.ok()) return FromRocks(rs, "step 5: read S entry");
  auto sv = values::DecodeSubjectValue(raw);
  if (!sv.ok()) return sv.status();
  const std::string external_id = sv.value().external_id;
  LockManager::ExternalGuard ext_lock(locks_, external_id);
  LockManager::SubjectGuard lock(locks_, token, LockManager::Mode::kExclusive);
  auto q = ReadRequest(request_id);
  if (!q.ok()) return q.status();
  if (q.value().state != RequestState::kKeyRemoved) return Status::Ok();
  rs = db_->raw()->Get(rocksdb::ReadOptions(), db_->subject_index(), skey.value(), &raw);
  if (!rs.ok()) return FromRocks(rs, "step 5: read S entry");
  sv = values::DecodeSubjectValue(raw);
  if (!sv.ok()) return sv.status();
  auto ekey = keys::Encode(keys::ExternalKey{external_id});
  auto mkey = keys::Encode(keys::ErasedMarkerKey{token});
  if (!ekey.ok()) return ekey.status();
  if (!mkey.ok()) return mkey.status();
  const std::uint64_t versions_erased = sv.value().version_count;
  FL_FAILPOINT("erasure.step5.before_write", request_id);
  RequestValue v = q.value();
  v.state = RequestState::kCleanupPending;
  v.last_error = 0;
  // One synchronous WriteBatch: DeleteRange over the subject's versions, V, R and H
  // ranges; delete E and S; write the M marker (D11); set the Q state (and X state). The
  // deadline was set at authorization (D13) and is kept.
  auto t = CommitRequest(request_id, v, true, [&](TxTime at) { v.tombstoned_at = at; },
                         [&](TxTime at, rocksdb::WriteBatch& batch) -> Status {
                           const keys::KeyRange ranges[] = {keys::SubjectVersionRange(token), keys::RetentionRange(token),
                                                            keys::HoldRange(token)};
                           const keys::KeyRange vr = keys::VersionRange(token);
                           batch.DeleteRange(db_->versions(), vr.start, vr.end);
                           batch.DeleteRange(db_->subject_index(), ranges[0].start, ranges[0].end);
                           batch.DeleteRange(db_->policy_state(), ranges[1].start, ranges[1].end);
                           batch.DeleteRange(db_->policy_state(), ranges[2].start, ranges[2].end);
                           batch.Delete(db_->subject_index(), ekey.value());
                           batch.Delete(db_->subject_index(), skey.value());
                           values::ErasedMarkerValue m;
                           m.token = token;
                           m.request_id = request_id;
                           m.erased_at = at;
                           m.versions_erased = versions_erased;
                           batch.Put(db_->audit_meta(), mkey.value(), values::Encode(m));
                           return Status::Ok();
                         });
  if (!t.ok()) return t.status();
  {
    std::lock_guard<std::mutex> g(er_->mu);
    er_->external_ids[request_id] = external_id;  // memory only (D22)
  }
  Emit(EventType::kTombstoned, request_id, token, {{"versions_erased", JInt(static_cast<std::int64_t>(versions_erased))}});
  Emit(EventType::kCleanupQueued, request_id, token, {{"deadline", JInt(v.deadline)}});
  std::uint64_t floor = open_seq_;  // blocked before a restart: no older snapshot survives it
  {
    std::lock_guard<std::mutex> g(er_->mu);
    auto it = er_->block_seq.find(request_id);
    if (it != er_->block_seq.end()) floor = it->second;
  }
  EnqueueCleanup({request_id, token, external_id, v.deadline, v.authorized_at, floor});
  FL_FAILPOINT("erasure.step5.after_write", request_id);
  return Status::Ok();
}

std::string TokenStatus::ToString() const {
  if (kind == Kind::kActive) return "ACTIVE";
  std::string out = "ERASED request=" + std::to_string(request_id) + " state=" + values::RequestStateName(state);
  if (erased_at) out += " erased_at=" + std::to_string(*erased_at);
  if (versions_erased) out += " versions_erased=" + std::to_string(*versions_erased);
  return out;
}

Result<TokenStatus> Store::status_by_token(const keys::Token& token) const {
  NoteOperation();
  const rocksdb::ReadOptions ro;
  auto xkey = keys::Encode(keys::BlockedKey{token});
  if (!xkey.ok()) return xkey.status();
  std::string raw;
  rocksdb::Status s = db_->raw()->Get(ro, db_->policy_state(), xkey.value(), &raw);
  if (s.ok()) {
    auto x = values::DecodeBlockedValue(raw);
    if (!x.ok()) return x.status();
    TokenStatus out;
    out.kind = TokenStatus::Kind::kErased;
    out.request_id = x.value().request_id;
    out.state = x.value().state;
    auto mkey = keys::Encode(keys::ErasedMarkerKey{token});
    if (!mkey.ok()) return mkey.status();
    std::string mraw;
    rocksdb::Status ms = db_->raw()->Get(ro, db_->audit_meta(), mkey.value(), &mraw);
    if (ms.ok()) {
      auto m = values::DecodeErasedMarkerValue(mraw);
      if (!m.ok()) return m.status();
      out.erased_at = m.value().erased_at;
      out.versions_erased = m.value().versions_erased;
    } else if (!ms.IsNotFound()) {
      return FromRocks(ms, "read M entry");
    }
    return out;
  }
  if (!s.IsNotFound()) return FromRocks(s, "read X entry");
  auto skey = keys::Encode(keys::SubjectKey{token});
  if (!skey.ok()) return skey.status();
  s = db_->raw()->Get(ro, db_->subject_index(), skey.value(), &raw);
  if (s.IsNotFound()) return Status::NotFound("unknown token");
  if (!s.ok()) return FromRocks(s, "read S entry");
  return TokenStatus{};
}

// --------------------------------------------------------------- recovery ----

void Store::Emit(EventType type, std::int64_t request_id, const keys::Token& token,
                 json::Value::Object details) const {
  if (!audit_) return;
#ifdef FL_FAILPOINTS
  // T8: a kill between a durable write and its event (recovery appends it, recovered=true).
  if (!failpoint::Hit("audit.before_append", static_cast<std::int64_t>(type)).ok()) {
    ++audit_errors_;
    return;
  }
#endif
  if (!audit_->Append(RealTimeUs(), type, request_id, token, std::move(details)).ok()) ++audit_errors_;
}

Result<VerifyResult> Store::verify_log() const {
  NoteOperation();
  if (!audit_) return Status::NotFound("no audit log (log_dir not set)");
  return audit_->Verify();
}

Status Store::RecoverAuditEvents() {
  if (!audit_) return Status::Ok();
  auto all = ListErasureRequests();
  if (!all.ok()) return all.status();
  for (const ErasureStatus& r : all.value()) {
    const RequestValue& q = r.q;
    const std::set<EventType> have = audit_->TypesFor(r.request_id);
    auto add = [&](EventType t, json::Value::Object details) {
      if (have.count(t) != 0) return Status::Ok();
      details["recovered"] = json::Value::Bool(true);
      return audit_->Append(RealTimeUs(), t, r.request_id, q.token, std::move(details));
    };
    std::vector<std::pair<EventType, json::Value::Object>> implied;
    implied.push_back({EventType::kErasureRequested, {}});
    if (q.postponed_at != kNoTxTime) implied.push_back({EventType::kErasurePostponed, PostponedDetails(q)});
    if (q.authorized_at != kNoTxTime) implied.push_back({EventType::kErasureAuthorized, {{"deadline", JInt(q.deadline)}}});
    if (q.blocked_at != kNoTxTime) implied.push_back({EventType::kAccessBlocked, {}});
    if (q.key_removed_at != kNoTxTime &&
        have.count(EventType::kKeyRemoved) + have.count(EventType::kKeyRemovalSkipped) == 0) {
      implied.push_back({keys_ ? EventType::kKeyRemoved : EventType::kKeyRemovalSkipped, {}});
    }
    if (q.tombstoned_at != kNoTxTime) {
      auto ts = status_by_token(q.token);
      const std::int64_t n = ts.ok() && ts.value().versions_erased ? static_cast<std::int64_t>(*ts.value().versions_erased) : 0;
      implied.push_back({EventType::kTombstoned, {{"versions_erased", JInt(n)}}});
      implied.push_back({EventType::kCleanupQueued, {{"deadline", JInt(q.deadline)}}});
    }
    if (q.completed_at != kNoTxTime) {
      implied.push_back({EventType::kCleanupStarted, {{"attempt", JInt(q.attempt)}}});
      implied.push_back({EventType::kCleanupCompleted,
                         {{"duration_us", JInt(0)}, {"entries_scanned", JInt(0)}, {"external_id_checked", json::Value::Bool(false)},
                          {"files_scanned", JInt(0)}, {"hits", JInt(0)}}});
    }
    if (q.cancelled_at != kNoTxTime) implied.push_back({EventType::kErasureCancelled, {}});
    for (auto& [t, d] : implied) {
      Status st = add(t, std::move(d));
      if (!st.ok()) return st;
    }
  }
  return Status::Ok();
}

Status Store::RecoverErasures() {
  auto all = ListErasureRequests();
  if (!all.ok()) return all.status();
  std::vector<std::int64_t> step3;
  {
    std::lock_guard<std::mutex> g(er_->mu);
    for (const ErasureStatus& r : all.value()) {
      if (!IsOpen(r.q.state)) continue;
      er_->open_by_token[r.q.token] = r.request_id;
      switch (r.q.state) {
        case RequestState::kRequested:  // -> step 2
          er_->queue.insert(r.request_id);
          break;
        case RequestState::kPostponed:  // back into the recheck timer; one immediate recheck
          er_->postponed[r.request_id] = {r.q.token, r.q.recheck_day};
          er_->queue.insert(r.request_id);
          break;
        case RequestState::kAuthorized:  // -> step 3 before any operation is accepted
          step3.push_back(r.request_id);
          break;
        case RequestState::kAccessBlocked:  // -> step 4 unless paused (ADR-1)
          if (!r.q.stop_after_block) er_->queue.insert(r.request_id);
          break;
        case RequestState::kKeyRemoved:  // -> step 5
          er_->queue.insert(r.request_id);
          break;
        case RequestState::kCleanupPending:  // back into the cleanup queue (C, D)
          // External ID unknown after a restart (D22): whole E prefix, not checked.
          EnqueueCleanup({r.request_id, r.q.token, std::nullopt, r.q.deadline, r.q.authorized_at, open_seq_});
          break;
        default:
          break;
      }
    }
    UpdateMinRecheckLocked();
  }
  for (std::int64_t id : step3) {
    Status st = RunRequest(id);
    if (!st.ok()) return Status::Error("recovery of request " + std::to_string(id) + ": " + st.ToString());
  }
  return Status::Ok();
}

// ---------------------------------------------------- worker, timer, hooks ----

void Store::Enqueue(std::int64_t request_id) const {
  std::lock_guard<std::mutex> g(er_->mu);
  er_->queue.insert(request_id);
  er_->work_cv.notify_one();
}

void Store::RecheckSubject(const keys::Token& token) const {
  std::lock_guard<std::mutex> g(er_->mu);
  auto it = er_->open_by_token.find(token);
  if (it == er_->open_by_token.end()) return;
  if (er_->postponed.count(it->second) == 0) return;
  er_->queue.insert(it->second);
  er_->work_cv.notify_one();
}

void Store::UpdateMinRecheckLocked() const {
  Day m = kOpenValidEnd;
  for (const auto& [id, p] : er_->postponed) m = std::min(m, p.second);
  min_recheck_day_.store(m);
}

void Store::CollectDueLocked() const {
  const Day today = clock_->today();
  bool any = false;
  for (const auto& [id, p] : er_->postponed) {
    if (p.second != kOpenValidEnd && today >= p.second) {
      any |= er_->queue.insert(id).second;
    }
  }
  if (any) er_->work_cv.notify_one();
}

void Store::NoteOperation() const {
  if (!er_) return;
  const Day m = min_recheck_day_.load();
  if (m == kOpenValidEnd || clock_->today() < m) return;
  std::lock_guard<std::mutex> g(er_->mu);
  er_->timer_kick = true;
  er_->timer_cv.notify_one();
}

void Store::NotifyClockChanged() const {
  std::lock_guard<std::mutex> g(er_->mu);
  er_->timer_kick = true;
  er_->timer_cv.notify_one();
}

Result<Day> Store::advance_clock(SimClock& clock, std::int32_t days) {
  Status st = clock.advance_days(days);
  if (!st.ok()) return st;
  NotifyClockChanged();
  return clock.day();
}

void Store::WaitForErasureIdle() const {
  std::unique_lock<std::mutex> g(er_->mu);
  CollectDueLocked();  // a due recheck counts as work, even before the timer wakes
  er_->idle_cv.wait(g, [&] {
    return er_->dead || er_->stop || (er_->queue.empty() && er_->delayed.empty() && !er_->busy);
  });
  g.unlock();
  WaitForCleanupIdle();  // the worker enqueues cleanup at step 5; cleanup never feeds it back
}

bool Store::ErasureWorkerCrashed() const {
  std::lock_guard<std::mutex> g(er_->mu);
  return er_->dead;
}

void Store::StartErasureThreads() {
  er_->worker = std::thread([this] { WorkerLoop(); });
  er_->timer = std::thread([this] { TimerLoop(); });
  StartCleanupThreads();
}

void Store::StopErasureThreads() {
  if (!er_) return;
  {
    std::lock_guard<std::mutex> g(er_->mu);
    er_->stop = true;
    er_->work_cv.notify_all();
    er_->timer_cv.notify_all();
    er_->idle_cv.notify_all();
  }
  if (er_->worker.joinable()) er_->worker.join();
  if (er_->timer.joinable()) er_->timer.join();
  StopCleanupThreads();  // after the worker: it is the one that enqueues cleanup jobs
}

void Store::WorkerLoop() {
  std::unique_lock<std::mutex> g(er_->mu);
  while (true) {
    // Move retries that are due back into the queue.
    const auto now = std::chrono::steady_clock::now();
    for (auto it = er_->delayed.begin(); it != er_->delayed.end();) {
      if (it->second <= now) {
        er_->queue.insert(it->first);
        it = er_->delayed.erase(it);
      } else {
        ++it;
      }
    }
    if (er_->stop) break;
    if (er_->queue.empty()) {
      er_->idle_cv.notify_all();
      if (er_->delayed.empty()) {
        er_->work_cv.wait(g);
      } else {
        auto next = std::min_element(er_->delayed.begin(), er_->delayed.end(),
                                     [](const auto& a, const auto& b) { return a.second < b.second; });
        er_->work_cv.wait_until(g, next->second);
      }
      continue;
    }
    const std::int64_t id = *er_->queue.begin();  // request order (spec section 6)
    er_->queue.erase(er_->queue.begin());
    er_->busy = true;
    g.unlock();
    Status st;
    bool crashed = false;
    try {
      st = RunRequest(id);
    } catch (const failpoint::FailpointThrow&) {
      crashed = true;  // a test simulates the process dying here
    }
    g.lock();
    er_->busy = false;
    if (crashed) {
      er_->dead = true;
      er_->queue.clear();
      er_->delayed.clear();
      er_->idle_cv.notify_all();
      break;
    }
    if (!st.ok() && st.code() != Code::kNotFound) {
      er_->delayed[id] = std::chrono::steady_clock::now() + std::chrono::milliseconds(options_.step_retry_ms);
    }
    if (er_->queue.empty() && er_->delayed.empty()) er_->idle_cv.notify_all();
  }
}

void Store::TimerLoop() {
  std::unique_lock<std::mutex> g(er_->mu);
  while (!er_->stop) {
    if (options_.recheck_poll_ms > 0) {
      er_->timer_cv.wait_for(g, std::chrono::milliseconds(options_.recheck_poll_ms),
                             [&] { return er_->stop || er_->timer_kick; });
    } else {
      er_->timer_cv.wait(g, [&] { return er_->stop || er_->timer_kick; });
    }
    if (er_->stop) break;
    er_->timer_kick = false;
    if (!er_->dead) CollectDueLocked();
  }
}

}  // namespace forgetlsm
