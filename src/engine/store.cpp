#include "engine/store.h"

#include <openssl/rand.h>
#include <rocksdb/write_batch.h>

#include <algorithm>

#include "engine/aes_gcm_codec.h"
#include "engine/failpoint.h"

#include <filesystem>

namespace forgetlsm {

namespace {

constexpr std::size_t kMaxExternalIdBytes = 64;  // ADR-2 item 3

// Releases a RocksDB snapshot when it goes out of scope.
class SnapshotGuard {
 public:
  explicit SnapshotGuard(rocksdb::DB* db) : db_(db), snap_(db->GetSnapshot()) { ro_.snapshot = snap_; }
  ~SnapshotGuard() { db_->ReleaseSnapshot(snap_); }
  SnapshotGuard(const SnapshotGuard&) = delete;
  SnapshotGuard& operator=(const SnapshotGuard&) = delete;
  const rocksdb::ReadOptions& ro() const { return ro_; }

 private:
  rocksdb::DB* db_;
  const rocksdb::Snapshot* snap_;
  rocksdb::ReadOptions ro_;
};

keys::Token TokenFromBytes(const std::string& b) {
  keys::Token t{};
  std::copy(b.begin(), b.end(), t.begin());
  return t;
}

std::string TokenBytes(const keys::Token& t) {
  return std::string(reinterpret_cast<const char*>(t.data()), t.size());
}

}  // namespace

Result<std::unique_ptr<Store>> Store::Open(const std::string& path, bool create_if_missing,
                                           const Clock& clock, TxTimeSource& tx,
                                           std::unique_ptr<PayloadCodec> codec,
                                           StoreOptions options) {
  namespace fsys = std::filesystem;
  auto inside_dir = [](const std::string& a, const std::string& b) {  // a inside b (or equal)
    std::error_code ec;
    const fsys::path pa = fsys::weakly_canonical(a, ec), pb = fsys::weakly_canonical(b, ec);
    auto m = std::mismatch(pb.begin(), pb.end(), pa.begin(), pa.end());
    return m.first == pb.end();
  };
  if (!options.log_dir.empty() && (inside_dir(options.log_dir, path) || inside_dir(path, options.log_dir))) {
    return Status::Error("audit log directory must be outside the database directory");  // D16
  }
  std::unique_ptr<KeyManager> key_manager;
  if (options.encrypt) {
    // D9: the key store lives outside the RocksDB directory.
    if (codec) return Status::Error("encrypt=on uses its own codec; do not pass one");
    if (options.keys_dir.empty()) return Status::Error("encrypt=on needs a key directory");
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path dbp = fs::weakly_canonical(path, ec);
    const fs::path kp = fs::weakly_canonical(options.keys_dir, ec);
    auto inside = [](const fs::path& a, const fs::path& b) {  // a inside b (or equal)
      auto m = std::mismatch(b.begin(), b.end(), a.begin(), a.end());
      return m.first == b.end();
    };
    if (inside(kp, dbp) || inside(dbp, kp)) return Status::Error("key directory must be outside the database directory");
    auto km = KeyManager::Open(options.keys_dir);
    if (!km.ok()) return km.status();
    key_manager = std::move(km).value();
  }
  auto db = Db::Open(path, create_if_missing);
  if (!db.ok()) return db.status();
  std::unique_ptr<Store> s(new Store());
  s->clock_ = &clock;
  s->tx_ = &tx;
  s->keys_ = std::move(key_manager);
  if (s->keys_) {
    s->codec_ = std::make_unique<AesGcmCodec>(*s->keys_);
  } else {
    s->codec_ = codec ? std::move(codec) : std::make_unique<PlaintextCodec>();
  }
  s->options_ = options;
  s->options_.max_versions_per_commit =
      std::clamp(s->options_.max_versions_per_commit, 1, kMaxVersionsPerCommit);
  s->db_ = std::move(db).value();
  s->open_seq_ = s->db_->raw()->GetLatestSequenceNumber();
  // D3 after a restart: the next T must be above every transaction time stored, even if
  // the clock reads lower (ADR-9 item 1).
  auto floor = s->ScanMaxTxTime();
  if (!floor.ok()) return floor.status();
  if (floor.value() != kNoTxTime) tx.raise_floor(floor.value());
  // Spec section 6 recovery, before any operation is accepted.
  s->er_ = std::make_unique<ErasureRuntime>();
  s->cr_ = std::make_unique<CleanupRuntime>();
  s->cr_->paused = options.cleanup_start_paused;
  if (!options.log_dir.empty()) {
    auto log = AuditLog::Open(options.log_dir);
    if (!log.ok()) return log.status();
    s->audit_ = std::move(log).value();
    // Events implied by stored states but missing (a crash between write and append).
    Status ar = s->RecoverAuditEvents();
    if (!ar.ok()) return ar;
  }
  Status rec = s->RecoverErasures();
  if (!rec.ok()) return rec;
  s->StartErasureThreads();
  return s;
}

Store::~Store() { StopErasureThreads(); }

Result<TxTime> Store::ScanMaxTxTime() const {
  SnapshotGuard snap(db_->raw());
  TxTime max = kNoTxTime;
  // versions: tx_start, and tx_end when closed.
  {
    std::unique_ptr<rocksdb::Iterator> it(db_->raw()->NewIterator(snap.ro(), db_->versions()));
    for (it->SeekToFirst(); it->Valid(); it->Next()) {
      auto v = values::DecodeVersionValue(std::string_view(it->value().data(), it->value().size()));
      if (!v.ok()) return Status::Error("floor scan, versions value: " + v.status().ToString());
      max = std::max(max, v.value().tx_start);
      if (v.value().tx_end != kOpenTxEnd) max = std::max(max, v.value().tx_end);
    }
    if (!it->status().ok()) return FromRocks(it->status(), "floor scan versions");
  }
  // subject_index S entries: created_tx.
  {
    const std::string start(1, keys::kSubjectPrefix);
    const std::string end(1, static_cast<char>(keys::kSubjectPrefix + 1));
    rocksdb::ReadOptions ro = snap.ro();
    rocksdb::Slice upper(end);
    ro.iterate_upper_bound = &upper;
    std::unique_ptr<rocksdb::Iterator> it(db_->raw()->NewIterator(ro, db_->subject_index()));
    for (it->Seek(start); it->Valid(); it->Next()) {
      auto sv = values::DecodeSubjectValue(std::string_view(it->value().data(), it->value().size()));
      if (!sv.ok()) return Status::Error("floor scan, S value: " + sv.status().ToString());
      max = std::max(max, sv.value().created_tx);
    }
    if (!it->status().ok()) return FromRocks(it->status(), "floor scan S entries");
  }
  // policy_state H entries (hold_id, placed_at, released_at) and X entries (request_id).
  auto scan_prefix = [&](char prefix, auto&& fn) -> Status {
    const std::string start(1, prefix);
    const std::string end(1, static_cast<char>(prefix + 1));
    rocksdb::ReadOptions ro = snap.ro();
    rocksdb::Slice upper(end);
    ro.iterate_upper_bound = &upper;
    std::unique_ptr<rocksdb::Iterator> it(db_->raw()->NewIterator(ro, db_->policy_state()));
    for (it->Seek(start); it->Valid(); it->Next()) {
      Status st = fn(std::string_view(it->key().data(), it->key().size()),
                     std::string_view(it->value().data(), it->value().size()));
      if (!st.ok()) return st;
    }
    return FromRocks(it->status(), "floor scan policy_state");
  };
  Status st = scan_prefix(keys::kHoldPrefix, [&](std::string_view k, std::string_view v) -> Status {
    auto hk = keys::DecodeHoldKey(k);
    auto hv = values::DecodeHoldValue(v);
    if (!hk.ok() || !hv.ok()) return Status::Error("floor scan: bad H entry");
    max = std::max({max, hk.value().hold_id, hv.value().placed_at});
    if (!hv.value().active()) max = std::max(max, hv.value().released_at);
    return Status::Ok();
  });
  if (!st.ok()) return st;
  st = scan_prefix(keys::kBlockedPrefix, [&](std::string_view, std::string_view v) -> Status {
    auto xv = values::DecodeBlockedValue(v);
    if (!xv.ok()) return Status::Error("floor scan: bad X entry");
    max = std::max(max, xv.value().request_id);
    return Status::Ok();
  });
  if (!st.ok()) return st;
  // Q entries: request_id and every per-state timestamp and updated_at (ADR-11 item 1).
  // deadline is real time, not a transaction time, so it is not part of the floor.
  st = scan_prefix(keys::kRequestPrefix, [&](std::string_view k, std::string_view v) -> Status {
    auto qk = keys::DecodeRequestKey(k);
    auto qv = values::DecodeRequestValue(v);
    if (!qk.ok() || !qv.ok()) return Status::Error("floor scan: bad Q entry");
    max = std::max(max, qk.value().request_id);
    const values::RequestValue& q = qv.value();
    for (TxTime t : {q.requested_at, q.postponed_at, q.authorized_at, q.blocked_at, q.key_removed_at,
                     q.tombstoned_at, q.completed_at, q.cancelled_at, q.updated_at}) {
      if (t != kNoTxTime) max = std::max(max, t);
    }
    return Status::Ok();
  });
  if (!st.ok()) return st;
  // audit_meta M markers: erased_at (ADR-13).
  {
    std::unique_ptr<rocksdb::Iterator> it(db_->raw()->NewIterator(snap.ro(), db_->audit_meta()));
    for (it->SeekToFirst(); it->Valid(); it->Next()) {
      auto m = values::DecodeErasedMarkerValue(std::string_view(it->value().data(), it->value().size()));
      if (!m.ok()) return Status::Error("floor scan: bad M entry");
      max = std::max(max, m.value().erased_at);
    }
    if (!it->status().ok()) return FromRocks(it->status(), "floor scan M entries");
  }
  return max;
}

Status Store::Close() {
  // Callers must not close while operations are running; the commit mutex only makes
  // sure no commit is in flight.
  StopErasureThreads();
  LockManager::CommitGuard commit(locks_);
  return db_ ? db_->Close() : Status::Ok();
}

Status Store::check_subject_state(const rocksdb::ReadOptions& ro, const std::string& external_id,
                                  const std::optional<keys::Token>& token, Access access) const {
  if (!token) return Status::Ok();  // a new subject has no X entry
  auto xkey = keys::Encode(keys::BlockedKey{*token});
  if (!xkey.ok()) return xkey.status();
  std::string raw;
  rocksdb::Status s = db_->raw()->Get(ro, db_->policy_state(), xkey.value(), &raw);
  if (s.IsNotFound()) return Status::Ok();
  if (!s.ok()) return FromRocks(s, "read X entry");
  auto x = values::DecodeBlockedValue(raw);
  if (!x.ok()) return Status::Error("X entry: " + x.status().ToString());
  // Spec section 3: reads after ACCESS_BLOCKED return ERASED; writes from authorization
  // onward return SUBJECT_ERASING (authorization and blocking are one critical section,
  // spec section 5, so the X entry marks both).
  const std::string detail = "subject " + external_id + " is being erased (request " +
                             std::to_string(x.value().request_id) + ", " +
                             values::RequestStateName(x.value().state) + ")";
  return access == Access::kRead ? Status::Erased(detail) : Status::SubjectErasing(detail);
}

Result<values::RetentionValue> Store::ReadRetention(const rocksdb::ReadOptions& ro, const keys::Token& token,
                                                    std::uint64_t record_id) const {
  auto rkey = keys::Encode(keys::RetentionKey{token, record_id});
  if (!rkey.ok()) return Status::NotFound("unknown record");
  std::string raw;
  rocksdb::Status s = db_->raw()->Get(ro, db_->policy_state(), rkey.value(), &raw);
  if (s.IsNotFound()) return Status::NotFound("unknown record");
  if (!s.ok()) return FromRocks(s, "read R entry");
  return values::DecodeRetentionValue(raw);
}

Result<keys::Token> Store::ResolveSubject(const rocksdb::ReadOptions& ro,
                                          const std::string& external_id) const {
  if (external_id.empty() || external_id.size() > kMaxExternalIdBytes) {
    return Status::NotFound("unknown subject");
  }
  auto key = keys::Encode(keys::ExternalKey{external_id});
  if (!key.ok()) return key.status();
  std::string value;
  rocksdb::Status s = db_->raw()->Get(ro, db_->subject_index(), key.value(), &value);
  if (s.IsNotFound()) return Status::NotFound("unknown subject");
  if (!s.ok()) return FromRocks(s, "read E entry");
  if (value.size() != keys::kTokenSize) return Status::Error("E entry: token has wrong size");
  return TokenFromBytes(value);
}

Result<std::vector<Store::StoredVersion>> Store::ReadRecord(const rocksdb::ReadOptions& ro,
                                                            const keys::Token& token,
                                                            std::uint64_t record_id) const {
  auto range = keys::VersionRange(token, record_id);
  if (!range.ok()) return Status::NotFound("unknown record");
  rocksdb::ReadOptions opts = ro;
  rocksdb::Slice upper(range.value().end);
  opts.iterate_upper_bound = &upper;
  std::unique_ptr<rocksdb::Iterator> it(db_->raw()->NewIterator(opts, db_->versions()));
  std::vector<StoredVersion> out;
  for (it->Seek(range.value().start); it->Valid(); it->Next()) {
    auto key = keys::DecodeVersionKey(std::string_view(it->key().data(), it->key().size()));
    if (!key.ok()) return Status::Error("versions key: " + key.status().ToString());
    auto value = values::DecodeVersionValue(std::string_view(it->value().data(), it->value().size()));
    if (!value.ok()) return Status::Error("versions value: " + value.status().ToString());
    auto plain = codec_->Open(token, key.value().record_id, key.value().version_id,
                              value.value().sealed);
    if (!plain.ok()) return plain.status();
    StoredVersion sv;
    sv.version.record_id = key.value().record_id;
    sv.version.version_id = key.value().version_id;
    sv.version.valid_start = value.value().valid_start;
    sv.version.valid_end = value.value().valid_end;
    sv.version.tx_start = value.value().tx_start;
    sv.version.tx_end = value.value().tx_end;
    sv.version.payload = std::move(plain).value();
    sv.value = std::move(value).value();
    out.push_back(std::move(sv));
  }
  if (!it->status().ok()) return FromRocks(it->status(), "scan versions");
  if (out.empty()) return Status::NotFound("unknown record");
  return out;
}

Result<keys::Token> Store::NewToken(const rocksdb::ReadOptions& ro) const {
  for (int attempt = 0; attempt < 8; ++attempt) {
    keys::Token t{};
    if (RAND_bytes(t.data(), static_cast<int>(t.size())) != 1) {
      return Status::Error("RAND_bytes failed");
    }
    auto skey = keys::Encode(keys::SubjectKey{t});
    if (!skey.ok()) return skey.status();
    std::string ignored;
    rocksdb::Status s = db_->raw()->Get(ro, db_->subject_index(), skey.value(), &ignored);
    if (s.IsNotFound()) return t;  // 128 random bits; a collision is practically impossible
    if (!s.ok()) return FromRocks(s, "read S entry");
  }
  return Status::Error("could not draw an unused subject token");
}

// ------------------------------------------------------------------ writes ----

Result<std::uint64_t> Store::insert_record(const std::string& external_id, Day valid_from,
                                           const std::string& payload, Day retention_until,
                                           std::uint8_t policy_class) {
  if (external_id.empty() || external_id.size() > kMaxExternalIdBytes) {
    return Status::Error("external ID must be 1 to 64 bytes");
  }
  NoteOperation();
  if (!(valid_from < kOpenValidEnd)) {
    return Status::InvalidInterval("valid_from must be before the open end");
  }
  // Lock order (lock_manager.h): external-ID stripe -> subject stripe -> commit mutex.
  // The external-ID stripe makes "resolve or create the subject" atomic for this
  // external ID, so concurrent first inserts create exactly one subject (ADR-8).
  LockManager::ExternalGuard external_lock(locks_, external_id);
  // Reads the latest state: every other writer of this subject is excluded by the locks.
  const rocksdb::ReadOptions ro;
  auto token_or = ResolveSubject(ro, external_id);
  const bool new_subject = !token_or.ok();
  if (new_subject && token_or.status().code() != Code::kNotFound) return token_or.status();
  std::optional<keys::Token> existing;
  std::optional<LockManager::SubjectGuard> subject_lock;
  if (!new_subject) {
    existing = token_or.value();
    subject_lock.emplace(locks_, token_or.value(), LockManager::Mode::kExclusive);
  }
  Status state = check_subject_state(ro, external_id, existing, Access::kWrite);
  if (!state.ok()) return state;

  keys::Token token{};
  values::SubjectValue subject;
  if (new_subject) {
    auto t = NewToken(ro);
    if (!t.ok()) return t.status();
    token = t.value();
    // Nobody can reach the new token before the commit; locked for uniformity.
    subject_lock.emplace(locks_, token, LockManager::Mode::kExclusive);
    // The subject's key is durable before any data sealed with it (ADR-12 item 2). If the
    // insert then fails, the key file is an orphan no data refers to.
    if (keys_) {
      Status k = keys_->Create(token);
      if (!k.ok()) return k;
    }
  } else {
    token = token_or.value();
    auto skey = keys::Encode(keys::SubjectKey{token});
    if (!skey.ok()) return skey.status();
    std::string raw;
    rocksdb::Status s = db_->raw()->Get(ro, db_->subject_index(), skey.value(), &raw);
    if (!s.ok()) return FromRocks(s, "read S entry");
    auto sv = values::DecodeSubjectValue(raw);
    if (!sv.ok()) return sv.status();
    subject = std::move(sv).value();
  }

  FL_FAILPOINT("insert.before_build", 0);

  // Commit mutex from drawing T to the end of the write: T order = commit order (D3).
  // One commit, one transaction time; ordinal 0 so record_id = version_id.
  LockManager::CommitGuard commit(locks_);
  const TxTime t = tx_->next();
  const std::uint64_t id = MakeVersionId(t, 0);
  if (new_subject) {
    subject.external_id = external_id;
    subject.created_tx = t;
  }
  subject.record_count += 1;
  subject.version_count += 1;

  values::VersionValue value;
  value.policy_class = policy_class;
  value.valid_start = valid_from;
  value.valid_end = kOpenValidEnd;
  value.tx_start = t;
  value.tx_end = kOpenTxEnd;
  auto sealed = codec_->Seal(token, id, id, payload);
  if (!sealed.ok()) return sealed.status();
  value.sealed = std::move(sealed).value();

  auto ekey = keys::Encode(keys::ExternalKey{external_id});
  auto skey = keys::Encode(keys::SubjectKey{token});
  auto vkey = keys::Encode(keys::VersionKey{token, id, id});
  auto ixkey = keys::Encode(keys::SubjectVersionKey{token, id, id});
  auto rkey = keys::Encode(keys::RetentionKey{token, id});
  auto sval = values::Encode(subject);
  for (const Status* st : {&ekey.status(), &skey.status(), &vkey.status(), &ixkey.status(),
                           &rkey.status(), &sval.status()}) {
    if (!st->ok()) return *st;
  }

  rocksdb::WriteBatch batch;
  if (new_subject) batch.Put(db_->subject_index(), ekey.value(), TokenBytes(token));
  batch.Put(db_->versions(), vkey.value(), values::Encode(value));
  batch.Put(db_->subject_index(), ixkey.value(), "");
  batch.Put(db_->policy_state(), rkey.value(),
            values::Encode(values::RetentionValue{retention_until, policy_class}));
  batch.Put(db_->subject_index(), skey.value(), sval.value());
  FL_FAILPOINT("insert.after_build", t);
  rocksdb::Status s = db_->raw()->Write(db_->ordinary_write(), &batch);
  if (!s.ok()) return FromRocks(s, "insert_record write");
  logical_bytes_ += vkey.value().size() + payload.size();
  FL_FAILPOINT("insert.after_write", t);
  // Recheck trigger (spec section 5): a new record can add a blocker.
  if (!new_subject) RecheckSubject(token);
  return id;
}

Result<std::vector<std::uint64_t>> Store::correct(const std::string& external_id,
                                                  std::uint64_t record_id, Day valid_from,
                                                  Day valid_to, const std::string& payload) {
  NoteOperation();
  // Spec section 4 step 1: take the subject's exclusive lock. The token is found first,
  // then confirmed under the lock (the mapping could change in between once erasure
  // deletes E entries, P3); on a change, try again.
  const rocksdb::ReadOptions ro;
  for (int attempt = 0; attempt < 8; ++attempt) {
    auto before = ResolveSubject(ro, external_id);
    if (!before.ok()) return before.status();
    LockManager::SubjectGuard subject_lock(locks_, before.value(), LockManager::Mode::kExclusive);
    auto token = ResolveSubject(ro, external_id);
    if (!token.ok()) return token.status();
    if (token.value() == before.value()) {
      return CorrectLocked(external_id, token.value(), record_id, valid_from, valid_to, payload);
    }
  }
  return Status::Error("subject mapping changed during correct; retries exhausted");
}

Result<std::vector<std::uint64_t>> Store::CorrectLocked(const std::string& external_id,
                                                        const keys::Token& token,
                                                        std::uint64_t record_id, Day valid_from,
                                                        Day valid_to, const std::string& payload) {
  const Day a = valid_from;
  const Day e = valid_to;
  // Latest state: other writers of this subject are excluded by the subject lock.
  const rocksdb::ReadOptions ro;
  // Spec section 4 step 1 (continued): the erasure check (filled in by P3).
  Status state = check_subject_state(ro, external_id, token, Access::kWrite);
  if (!state.ok()) return state;
  auto stored_or = ReadRecord(ro, token, record_id);
  if (!stored_or.ok()) return stored_or.status();
  if (!(a < e)) return Status::InvalidInterval("valid_from must be before valid_to");
  const std::vector<StoredVersion>& stored = stored_or.value();

  // Step 2: the believed set B (tx_end open), walked by valid_start ascending (ADR-5).
  std::vector<const StoredVersion*> believed;
  for (const StoredVersion& sv : stored) {
    if (sv.version.tx_end == kOpenTxEnd) believed.push_back(&sv);
  }
  std::sort(believed.begin(), believed.end(), [](const StoredVersion* x, const StoredVersion* y) {
    return x->version.valid_start < y->version.valid_start ||
           (x->version.valid_start == y->version.valid_start &&
            x->version.version_id < y->version.version_id);
  });
  // Step 3 overlap test: b.valid_start < e and b.valid_end > a.
  std::vector<const StoredVersion*> overlapping;
  for (const StoredVersion* b : believed) {
    if (b->version.valid_start < e && b->version.valid_end > a) overlapping.push_back(b);
  }
  // Versions this commit writes, known before T is drawn (ADR-5 items 3 and 5).
  int needed = 1;
  for (const StoredVersion* b : overlapping) {
    if (b->version.valid_start < a) ++needed;
    if (b->version.valid_end > e) ++needed;
  }
  if (needed > options_.max_versions_per_commit) {
    return Status::TooManyVersions("commit needs " + std::to_string(needed) + " versions, limit " +
                                   std::to_string(options_.max_versions_per_commit));
  }

  auto skey = keys::Encode(keys::SubjectKey{token});
  if (!skey.ok()) return skey.status();
  std::string sraw;
  rocksdb::Status rs = db_->raw()->Get(ro, db_->subject_index(), skey.value(), &sraw);
  if (!rs.ok()) return FromRocks(rs, "read S entry");
  auto subject_or = values::DecodeSubjectValue(sraw);
  if (!subject_or.ok()) return subject_or.status();
  values::SubjectValue subject = std::move(subject_or).value();

  FL_FAILPOINT("correct.before_build", 0);

  // Commit mutex from drawing T to the end of the write: T order = commit order (D3).
  LockManager::CommitGuard commit(locks_);
  const TxTime t = tx_->next();
  rocksdb::WriteBatch batch;
  std::vector<std::uint64_t> new_ids;
  int ordinal = 0;
  // Writes a new version [vs, ve) x [T, open) with a fresh version_id and seal (D7:
  // remainders are re-sealed because the associated data contains the version_id).
  auto write_new = [&](Day vs, Day ve, const std::string& plain,
                       std::uint8_t policy_class) -> Status {
    const std::uint64_t vid = MakeVersionId(t, ordinal++);
    values::VersionValue v;
    v.policy_class = policy_class;
    v.valid_start = vs;
    v.valid_end = ve;
    v.tx_start = t;
    v.tx_end = kOpenTxEnd;
    auto sealed = codec_->Seal(token, record_id, vid, plain);
    if (!sealed.ok()) return sealed.status();
    v.sealed = std::move(sealed).value();
    auto vkey = keys::Encode(keys::VersionKey{token, record_id, vid});
    auto ixkey = keys::Encode(keys::SubjectVersionKey{token, record_id, vid});
    if (!vkey.ok()) return vkey.status();
    if (!ixkey.ok()) return ixkey.status();
    batch.Put(db_->versions(), vkey.value(), values::Encode(v));
    batch.Put(db_->subject_index(), ixkey.value(), "");  // step 5: V entry
    new_ids.push_back(vid);
    return Status::Ok();
  };

  for (const StoredVersion* b : overlapping) {
    // (a) rewrite b with tx_end = T; its sealed payload is unchanged (the associated
    // data has no tx_end, D7).
    values::VersionValue closed = b->value;
    closed.tx_end = t;
    auto bkey = keys::Encode(keys::VersionKey{token, record_id, b->version.version_id});
    if (!bkey.ok()) return bkey.status();
    batch.Put(db_->versions(), bkey.value(), values::Encode(closed));
    // (b) left remainder [b.valid_start, a) with b's payload.
    if (b->version.valid_start < a) {
      Status st = write_new(b->version.valid_start, a, b->version.payload, b->value.policy_class);
      if (!st.ok()) return st;
    }
    // (c) right remainder [e, b.valid_end) with b's payload.
    if (b->version.valid_end > e) {
      Status st = write_new(e, b->version.valid_end, b->version.payload, b->value.policy_class);
      if (!st.ok()) return st;
    }
  }
  // Step 4: the new version [a, e). policy_class is the record's (every version of a
  // record carries the same one).
  Status st = write_new(a, e, payload, stored.front().value.policy_class);
  if (!st.ok()) return st;

  // Step 5: S counts.
  subject.version_count += new_ids.size();
  auto sval = values::Encode(subject);
  if (!sval.ok()) return sval.status();
  batch.Put(db_->subject_index(), skey.value(), sval.value());

  FL_FAILPOINT("correct.after_build", t);
  rs = db_->raw()->Write(db_->ordinary_write(), &batch);
  if (!rs.ok()) return FromRocks(rs, "correct write");
  logical_bytes_ += keys::kVersionKeySize + payload.size();
  FL_FAILPOINT("correct.after_write", t);
  return new_ids;
}

// ------------------------------------------------------ retention and holds ----

Status Store::set_retention(const std::string& external_id, std::uint64_t record_id, Day retention_until) {
  NoteOperation();
  return WithSubjectLock<Status>(external_id, LockManager::Mode::kExclusive, [&](const keys::Token& token) -> Status {
    const rocksdb::ReadOptions ro;  // latest state under the exclusive lock
    Status state = check_subject_state(ro, external_id, token, Access::kWrite);  // Freeze (spec 5)
    if (!state.ok()) return state;
    auto r = ReadRetention(ro, token, record_id);
    if (!r.ok()) return r.status();
    auto rkey = keys::Encode(keys::RetentionKey{token, record_id});
    if (!rkey.ok()) return rkey.status();
    values::RetentionValue v = r.value();
    v.retention_until = retention_until;
    {
      LockManager::CommitGuard commit(locks_);
      tx_->next();  // one commit, one T; the R value has no field for it (ADR-10 item 3)
      rocksdb::WriteBatch batch;
      batch.Put(db_->policy_state(), rkey.value(), values::Encode(v));
      rocksdb::Status s = db_->raw()->Write(db_->ordinary_write(), &batch);
      if (!s.ok()) return FromRocks(s, "set_retention write");
    }
    Emit(EventType::kRetentionChanged, 0, token, {{"retention_until", JStr(FormatDay(retention_until))}});
    RecheckSubject(token);  // recheck trigger (spec section 5)
    return Status::Ok();
  });
}

Result<std::int64_t> Store::place_hold(const std::string& external_id, values::HoldScope scope,
                                       std::uint64_t record_id) {
  NoteOperation();
  return WithSubjectLock<Result<std::int64_t>>(
      external_id, LockManager::Mode::kExclusive, [&](const keys::Token& token) -> Result<std::int64_t> {
        const rocksdb::ReadOptions ro;
        Status state = check_subject_state(ro, external_id, token, Access::kWrite);  // Freeze (spec 5)
        if (!state.ok()) return state;
        if (scope == values::HoldScope::kSubject) {
          if (record_id != 0) return Status::Error("a SUBJECT hold takes no record_id");
        } else {
          auto r = ReadRetention(ro, token, record_id);
          if (!r.ok()) return r.status();
        }
        TxTime t = 0;
        {
          LockManager::CommitGuard commit(locks_);
          t = tx_->next();  // hold_id = T (spec section 2)
          auto hkey = keys::Encode(keys::HoldKey{token, t});
          if (!hkey.ok()) return hkey.status();
          values::HoldValue h{scope, record_id, t, kOpenTxEnd};
          rocksdb::WriteBatch batch;
          batch.Put(db_->policy_state(), hkey.value(), values::Encode(h));
          rocksdb::Status s = db_->raw()->Write(db_->ordinary_write(), &batch);
          if (!s.ok()) return FromRocks(s, "place_hold write");
        }
        Emit(EventType::kHoldPlaced, 0, token, {{"scope", JStr(values::HoldScopeName(scope))}});
        return t;
      });
}

Status Store::release_hold(std::int64_t hold_id) {
  NoteOperation();
  // Find the subject: H keys are token-first, so scan every H key for this hold_id
  // (ADR-10 item 4). Then lock the subject and look again under the lock.
  for (int attempt = 0; attempt < 8; ++attempt) {
    std::optional<keys::Token> found;
    {
      const std::string start(1, keys::kHoldPrefix);
      const std::string end(1, static_cast<char>(keys::kHoldPrefix + 1));
      rocksdb::ReadOptions ro;
      rocksdb::Slice upper(end);
      ro.iterate_upper_bound = &upper;
      std::unique_ptr<rocksdb::Iterator> it(db_->raw()->NewIterator(ro, db_->policy_state()));
      for (it->Seek(start); it->Valid(); it->Next()) {
        auto hk = keys::DecodeHoldKey(std::string_view(it->key().data(), it->key().size()));
        if (!hk.ok()) return Status::Error("H key: " + hk.status().ToString());
        if (hk.value().hold_id == hold_id) {
          found = hk.value().token;
          break;
        }
      }
      if (!it->status().ok()) return FromRocks(it->status(), "scan H entries");
    }
    if (!found) return Status::NotFound("unknown hold");
    LockManager::SubjectGuard subject_lock(locks_, *found, LockManager::Mode::kExclusive);
    auto hkey = keys::Encode(keys::HoldKey{*found, hold_id});
    if (!hkey.ok()) return hkey.status();
    std::string raw;
    rocksdb::Status s = db_->raw()->Get(rocksdb::ReadOptions(), db_->policy_state(), hkey.value(), &raw);
    if (s.IsNotFound()) continue;  // removed meanwhile (erasure step 5, later): look again
    if (!s.ok()) return FromRocks(s, "read H entry");
    auto h = values::DecodeHoldValue(raw);
    if (!h.ok()) return h.status();
    if (!h.value().active()) return Status::NotFound("hold already released");
    // No erasure check: release_hold is allowed on a blocked subject (ADR-10 item 4).
    values::HoldValue v = h.value();
    {
      LockManager::CommitGuard commit(locks_);
      v.released_at = tx_->next();
      rocksdb::WriteBatch batch;
      batch.Put(db_->policy_state(), hkey.value(), values::Encode(v));
      s = db_->raw()->Write(db_->ordinary_write(), &batch);
      if (!s.ok()) return FromRocks(s, "release_hold write");
    }
    Emit(EventType::kHoldReleased, 0, *found, {{"scope", JStr(values::HoldScopeName(v.scope))}});
    RecheckSubject(*found);  // recheck trigger (spec section 5)
    return Status::Ok();
  }
  return Status::NotFound("unknown hold");
}

Result<Eligibility> Store::EvaluateEligibility(const std::string& external_id) const {
  NoteOperation();
  // Spec section 6 step 2: evaluated under the subject's exclusive lock.
  return WithSubjectLock<Result<Eligibility>>(
      external_id, LockManager::Mode::kExclusive, [&](const keys::Token& token) -> Result<Eligibility> {
        const rocksdb::ReadOptions ro;
        Status state = check_subject_state(ro, external_id, token, Access::kWrite);
        if (!state.ok()) return state;
        return EligibilityLocked(ro, token);
      });
}

Result<Eligibility> Store::EligibilityLocked(const rocksdb::ReadOptions& ro, const keys::Token& token) const {
  std::vector<RecordRetention> records;
  std::vector<HoldInfo> holds;
  auto scan = [&](const keys::KeyRange& range, auto&& fn) -> Status {
    rocksdb::ReadOptions o = ro;
    rocksdb::Slice upper(range.end);
    o.iterate_upper_bound = &upper;
    std::unique_ptr<rocksdb::Iterator> it(db_->raw()->NewIterator(o, db_->policy_state()));
    for (it->Seek(range.start); it->Valid(); it->Next()) {
      Status st = fn(std::string_view(it->key().data(), it->key().size()),
                     std::string_view(it->value().data(), it->value().size()));
      if (!st.ok()) return st;
    }
    return FromRocks(it->status(), "scan policy_state");
  };
  Status st = scan(keys::RetentionRange(token), [&](std::string_view k, std::string_view v) -> Status {
    auto rk = keys::DecodeRetentionKey(k);
    auto rv = values::DecodeRetentionValue(v);
    if (!rk.ok() || !rv.ok()) return Status::Error("bad R entry");
    records.push_back({rk.value().record_id, rv.value().retention_until});
    return Status::Ok();
  });
  if (!st.ok()) return st;
  st = scan(keys::HoldRange(token), [&](std::string_view k, std::string_view v) -> Status {
    auto hk = keys::DecodeHoldKey(k);
    auto hv = values::DecodeHoldValue(v);
    if (!hk.ok() || !hv.ok()) return Status::Error("bad H entry");
    holds.push_back({hk.value().hold_id, hv.value()});
    return Status::Ok();
  });
  if (!st.ok()) return st;
  return forgetlsm::EvaluateEligibility(clock_->today(), records, holds);
}

#ifdef FL_FAILPOINTS
Status Store::TestOnlyWriteBlockedEntry(const std::string& external_id, std::int64_t request_id,
                                        values::RequestState state) {
  return WithSubjectLock<Status>(external_id, LockManager::Mode::kExclusive, [&](const keys::Token& token) -> Status {
    auto xkey = keys::Encode(keys::BlockedKey{token});
    if (!xkey.ok()) return xkey.status();
    rocksdb::WriteBatch batch;
    batch.Put(db_->policy_state(), xkey.value(), values::Encode(values::BlockedValue{request_id, state}));
    LockManager::CommitGuard commit(locks_);
    rocksdb::Status s = db_->raw()->Write(db_->durable_write(), &batch);  // erasure state: sync
    return s.ok() ? Status::Ok() : FromRocks(s, "X entry write");
  });
}
#endif

// ------------------------------------------------------------------- reads ----

Result<std::vector<Version>> Store::ReadForQuery(const std::string& external_id,
                                                 std::uint64_t record_id) const {
  NoteOperation();
  // Spec section 9: take the subject stripe shared, then read under a snapshot taken
  // while holding it. The token is found first and confirmed under the lock.
  for (int attempt = 0; attempt < 8; ++attempt) {
    auto before = ResolveSubject(rocksdb::ReadOptions(), external_id);
    if (!before.ok()) return before.status();
    LockManager::SubjectGuard subject_lock(locks_, before.value(), LockManager::Mode::kShared);
    SnapshotGuard snap(db_->raw());
    auto token = ResolveSubject(snap.ro(), external_id);
    if (!token.ok()) return token.status();
    if (token.value() != before.value()) continue;
    Status state = check_subject_state(snap.ro(), external_id, token.value(), Access::kRead);
    if (!state.ok()) return state;
    auto stored = ReadRecord(snap.ro(), token.value(), record_id);
    if (!stored.ok()) return stored.status();
    std::vector<Version> out;
    out.reserve(stored.value().size());
    for (auto& sv : std::move(stored).value()) out.push_back(std::move(sv.version));
    return out;
  }
  return Status::Error("subject mapping changed during read; retries exhausted");
}

Result<Version> Store::read_current(const std::string& external_id,
                                    std::uint64_t record_id) const {
  return read_valid_at(external_id, record_id, clock_->today());
}

Result<Version> Store::read_valid_at(const std::string& external_id, std::uint64_t record_id,
                                     Day v) const {
  auto all = ReadForQuery(external_id, record_id);
  if (!all.ok()) return all.status();
  for (Version& x : std::move(all).value()) {
    if (x.tx_end == kOpenTxEnd && x.valid_start <= v && v < x.valid_end) return std::move(x);
  }
  return Status::NotFound("no believed version valid at " + FormatDay(v));
}

Result<std::vector<Version>> Store::read_known_at(const std::string& external_id,
                                                  std::uint64_t record_id, TxTime k) const {
  auto all = ReadForQuery(external_id, record_id);
  if (!all.ok()) return all.status();
  std::vector<Version> out;
  for (Version& x : std::move(all).value()) {
    if (x.tx_start <= k && k < x.tx_end) out.push_back(std::move(x));
  }
  return out;
}

Result<std::vector<Version>> Store::read_bitemporal(const std::string& external_id,
                                                    std::uint64_t record_id, Day v,
                                                    TxTime k) const {
  auto all = ReadForQuery(external_id, record_id);
  if (!all.ok()) return all.status();
  std::vector<Version> out;
  for (Version& x : std::move(all).value()) {
    if (Matches(x, v, k)) out.push_back(std::move(x));
  }
  return out;
}

Result<std::vector<Version>> Store::history(const std::string& external_id,
                                            std::uint64_t record_id) const {
  return ReadForQuery(external_id, record_id);
}

// -------------------------------------------------------------- inspection ----

Result<SubjectInfo> Store::describe_subject(const std::string& external_id) const {
  NoteOperation();
  for (int attempt = 0; attempt < 8; ++attempt) {
    auto before = ResolveSubject(rocksdb::ReadOptions(), external_id);
    if (!before.ok()) return before.status();
    LockManager::SubjectGuard subject_lock(locks_, before.value(), LockManager::Mode::kShared);
    SnapshotGuard snap(db_->raw());
    auto token = ResolveSubject(snap.ro(), external_id);
    if (!token.ok()) return token.status();
    if (token.value() != before.value()) continue;
    Status state = check_subject_state(snap.ro(), external_id, token.value(), Access::kRead);
    if (!state.ok()) return state;
    SubjectInfo info;
    info.token = token.value();
    auto scan = [&](const keys::KeyRange& r, const std::function<Status(std::string_view, std::string_view)>& fn) {
      rocksdb::ReadOptions ro = snap.ro();
      rocksdb::Slice upper(r.end);
      ro.iterate_upper_bound = &upper;
      std::unique_ptr<rocksdb::Iterator> it(db_->raw()->NewIterator(ro, db_->policy_state()));
      for (it->Seek(r.start); it->Valid(); it->Next()) {
        Status st = fn(std::string_view(it->key().data(), it->key().size()),
                       std::string_view(it->value().data(), it->value().size()));
        if (!st.ok()) return st;
      }
      return it->status().ok() ? Status::Ok() : FromRocks(it->status(), "describe_subject scan");
    };
    Status st = scan(keys::RetentionRange(info.token), [&](std::string_view k, std::string_view v) -> Status {
      auto rk = keys::DecodeRetentionKey(k);
      auto rv = values::DecodeRetentionValue(v);
      if (!rk.ok()) return rk.status();
      if (!rv.ok()) return rv.status();
      info.records.push_back({rk.value().record_id, rv.value().retention_until, rv.value().policy_class});
      return Status::Ok();
    });
    if (!st.ok()) return st;
    st = scan(keys::HoldRange(info.token), [&](std::string_view k, std::string_view v) -> Status {
      auto hk = keys::DecodeHoldKey(k);
      auto hv = values::DecodeHoldValue(v);
      if (!hk.ok()) return hk.status();
      if (!hv.ok()) return hv.status();
      info.holds.emplace_back(hk.value().hold_id, hv.value());
      return Status::Ok();
    });
    if (!st.ok()) return st;
    return info;
  }
  return Status::Error("subject mapping changed during read; retries exhausted");
}

Result<std::vector<Store::SubjectDump>> Store::DumpAll() const {
  SnapshotGuard snap(db_->raw());
  std::vector<SubjectDump> out;
  const keys::KeyRange all_e = keys::AllExternalRange();
  rocksdb::ReadOptions eo = snap.ro();
  rocksdb::Slice e_upper(all_e.end);
  eo.iterate_upper_bound = &e_upper;
  std::unique_ptr<rocksdb::Iterator> it(db_->raw()->NewIterator(eo, db_->subject_index()));
  for (it->Seek(all_e.start); it->Valid(); it->Next()) {
    auto ek = keys::DecodeExternalKey(std::string_view(it->key().data(), it->key().size()));
    if (!ek.ok()) return Status::Error("E key: " + ek.status().ToString());
    if (it->value().size() != keys::kTokenSize) return Status::Error("E value: wrong token size");
    SubjectDump d;
    d.external_id = ek.value().external_id;
    d.token = TokenFromBytes(it->value().ToString());

    auto skey = keys::Encode(keys::SubjectKey{d.token});
    if (!skey.ok()) return skey.status();
    std::string raw;
    rocksdb::Status s = db_->raw()->Get(snap.ro(), db_->subject_index(), skey.value(), &raw);
    if (!s.ok()) return FromRocks(s, "S entry of " + d.external_id);
    auto sv = values::DecodeSubjectValue(raw);
    if (!sv.ok()) return sv.status();
    d.s = std::move(sv).value();

    auto scan = [&](rocksdb::ColumnFamilyHandle* cf, const keys::KeyRange& range,
                    auto&& fn) -> Status {
      rocksdb::ReadOptions o = snap.ro();
      rocksdb::Slice upper(range.end);
      o.iterate_upper_bound = &upper;
      std::unique_ptr<rocksdb::Iterator> i(db_->raw()->NewIterator(o, cf));
      for (i->Seek(range.start); i->Valid(); i->Next()) {
        Status st = fn(std::string_view(i->key().data(), i->key().size()),
                       std::string_view(i->value().data(), i->value().size()));
        if (!st.ok()) return st;
      }
      return FromRocks(i->status(), "scan");
    };
    Status st = scan(db_->subject_index(), keys::SubjectVersionRange(d.token),
                     [&](std::string_view k, std::string_view) -> Status {
                       auto vk = keys::DecodeSubjectVersionKey(k);
                       if (!vk.ok()) return vk.status();
                       d.v_keys.emplace(vk.value().record_id, vk.value().version_id);
                       return Status::Ok();
                     });
    if (!st.ok()) return st;
    st = scan(db_->policy_state(), keys::RetentionRange(d.token),
              [&](std::string_view k, std::string_view v) -> Status {
                auto rk = keys::DecodeRetentionKey(k);
                if (!rk.ok()) return rk.status();
                auto rv = values::DecodeRetentionValue(v);
                if (!rv.ok()) return rv.status();
                d.retention.emplace(rk.value().record_id, rv.value());
                return Status::Ok();
              });
    if (!st.ok()) return st;
    st = scan(db_->versions(), keys::VersionRange(d.token),
              [&](std::string_view k, std::string_view v) -> Status {
                auto vk = keys::DecodeVersionKey(k);
                if (!vk.ok()) return vk.status();
                auto vv = values::DecodeVersionValue(v);
                if (!vv.ok()) return vv.status();
                auto plain = codec_->Open(d.token, vk.value().record_id, vk.value().version_id,
                                          vv.value().sealed);
                if (!plain.ok()) return plain.status();
                Version x;
                x.record_id = vk.value().record_id;
                x.version_id = vk.value().version_id;
                x.valid_start = vv.value().valid_start;
                x.valid_end = vv.value().valid_end;
                x.tx_start = vv.value().tx_start;
                x.tx_end = vv.value().tx_end;
                x.payload = std::move(plain).value();
                d.records[x.record_id].push_back(std::move(x));
                return Status::Ok();
              });
    if (!st.ok()) return st;
    st = scan(db_->policy_state(), keys::HoldRange(d.token),
              [&](std::string_view k, std::string_view v) -> Status {
                auto hk = keys::DecodeHoldKey(k);
                if (!hk.ok()) return hk.status();
                auto hv = values::DecodeHoldValue(v);
                if (!hv.ok()) return hv.status();
                d.holds.emplace(hk.value().hold_id, hv.value());
                return Status::Ok();
              });
    if (!st.ok()) return st;
    {
      auto xkey = keys::Encode(keys::BlockedKey{d.token});
      if (!xkey.ok()) return xkey.status();
      std::string xraw;
      rocksdb::Status xs = db_->raw()->Get(snap.ro(), db_->policy_state(), xkey.value(), &xraw);
      if (xs.ok()) {
        auto xv = values::DecodeBlockedValue(xraw);
        if (!xv.ok()) return xv.status();
        d.blocked = xv.value();
      } else if (!xs.IsNotFound()) {
        return FromRocks(xs, "X entry of " + d.external_id);
      }
    }
    out.push_back(std::move(d));
  }
  if (!it->status().ok()) return FromRocks(it->status(), "scan E entries");
  return out;
}

}  // namespace forgetlsm
