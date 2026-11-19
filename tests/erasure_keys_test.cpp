// Erasure steps 4-5 with keys, configurations A-D (P4b, Prompt 9; spec sections 3, 6, D9,
// D11; ADR-12, ADR-13). Gate 2 tests:
//   T5/T6/T21 key-file parts (deferred by ADR-10 and ADR-11), T7 query suppression,
//   T8 crash recovery up to step 5 (SIGKILL child at each failpoint), T9 concurrent
//   writers, T10 key removal, T18 re-registration; step 5's tombstone and marker.
#include <gtest/gtest.h>
#include <rocksdb/db.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "engine/aes_gcm_codec.h"
#include "engine/failpoint.h"
#include "engine/invariants.h"
#include "engine/store.h"
#include "test_util.h"

namespace forgetlsm {
namespace {

using testing::TempDir;
using values::HoldScope;
using values::RequestState;

const Day kJan1 = DayFromCivil(2027, 1, 1);
const Day kMar1 = DayFromCivil(2027, 3, 1);
const Day kMar5 = DayFromCivil(2027, 3, 5);
const Day kMar10 = DayFromCivil(2027, 3, 10);
const Day kMar31 = DayFromCivil(2027, 3, 31);
const Day kJun1 = DayFromCivil(2027, 6, 1);
const Day kJun30 = DayFromCivil(2027, 6, 30);
const Day kJul1 = DayFromCivil(2027, 7, 1);


struct Config {
  const char* name;
  bool encrypt;
  CleanupMode cleanup;
};
const Config kConfigs[] = {{"A", false, CleanupMode::kBackground},
                           {"B", true, CleanupMode::kBackground},
                           {"C", false, CleanupMode::kPrioritized},
                           {"D", true, CleanupMode::kPrioritized}};

struct Env;
RequestState RestOf(const Env& e);

struct Env {
  explicit Env(bool encrypt = true, CleanupMode cleanup = CleanupMode::kPrioritized) : dir("ek") {
    options.encrypt = encrypt;
    if (encrypt) options.keys_dir = dir.sub("keys");
    options.cleanup = cleanup;
    options.real_time_us = [] { return std::int64_t{1'800'000'000'000'000}; };
    options.step_retry_ms = 20;
  }
  std::unique_ptr<Store> Open(const Clock& clock, TxTimeSource& tx, bool create = true) {
    auto s = Store::Open(db(), create, clock, tx, nullptr, options);
    EXPECT_TRUE(s.ok()) << s.status().ToString();
    return s.ok() ? std::move(s).value() : nullptr;
  }
  std::string db() const { return dir.sub("db"); }
  std::string KeyPath(const keys::Token& t) const { return dir.sub("keys") + "/" + keys::TokenHex(t); }
  TempDir dir;
  StoreOptions options;
};

// Where a request rests: COMPLETED with the scheduler (C, D); CLEANUP_PENDING in A and B
// until the file-check poller (Prompt 12).
RequestState RestOf(const Env& e) {
  return e.options.cleanup == CleanupMode::kPrioritized ? RequestState::kCompleted : RequestState::kCleanupPending;
}

std::string ReadFile(const std::string& path) {
  std::ifstream f(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(f), {});
}
bool Exists(const std::string& p) { return std::filesystem::exists(p); }

std::map<std::string, std::map<std::string, std::string>> RawDump(const std::string& path) {
  std::map<std::string, std::map<std::string, std::string>> out;
  std::vector<std::string> names;
  EXPECT_TRUE(rocksdb::DB::ListColumnFamilies(rocksdb::DBOptions(), path, &names).ok());
  std::vector<rocksdb::ColumnFamilyDescriptor> cfs;
  for (const auto& n : names) cfs.emplace_back(n, rocksdb::ColumnFamilyOptions());
  std::vector<rocksdb::ColumnFamilyHandle*> handles;
  rocksdb::DB* db = nullptr;
  rocksdb::Status s = rocksdb::DB::OpenForReadOnly(rocksdb::DBOptions(), path, cfs, &handles, &db);
  EXPECT_TRUE(s.ok()) << s.ToString();
  if (!s.ok()) return out;
  for (std::size_t i = 0; i < handles.size(); ++i) {
    std::unique_ptr<rocksdb::Iterator> it(db->NewIterator(rocksdb::ReadOptions(), handles[i]));
    for (it->SeekToFirst(); it->Valid(); it->Next()) out[names[i]][it->key().ToString()] = it->value().ToString();
  }
  for (auto* h : handles) db->DestroyColumnFamilyHandle(h);
  delete db;
  return out;
}

ErasureStatus StatusOf(const Store& s, std::int64_t id) { return s.erasure_status(id).value(); }

// Every read by external ID: ERASED before the tombstone, NOT_FOUND after it; never data.
void ExpectNoData(const Store& store, const std::string& ext, std::uint64_t rid, Code want, const char* when) {
  SCOPED_TRACE(when);
  const TxTime before = MidnightOf(kMar5) + 1, after = MidnightOf(kJul1) + 1'000'000;
  for (Day v : {kMar5, kJul1 + 100}) {
    for (TxTime k : {before, after}) {
      auto r = store.read_bitemporal(ext, rid, v, k);
      EXPECT_EQ(r.status().code(), want);
      EXPECT_EQ(r.status().message().find("CGPA"), std::string::npos) << "no payload bytes";
    }
    EXPECT_EQ(store.read_valid_at(ext, rid, v).status().code(), want);
  }
  EXPECT_EQ(store.read_current(ext, rid).status().code(), want);
  EXPECT_EQ(store.read_known_at(ext, rid, before).status().code(), want);
  EXPECT_EQ(store.read_known_at(ext, rid, after).status().code(), want);
  EXPECT_EQ(store.history(ext, rid).status().code(), want);
}

// ---------------------------------------------------- T5, T6, T21 key-file parts ----

TEST(T5Keys, KeyFileStaysWhilePostponedAndGoesAfterAuthorization) {
  Env env;
  SimClock clock(kMar10);
  TxTimeSource tx(clock);
  auto store = env.Open(clock, tx);
  ASSERT_NE(store, nullptr);
  auto rid = store->insert_record("S000001", kJan1, "CGPA=9.2", kJun30, 0).value();
  const keys::Token token = store->TokenOf("S000001").value();
  const std::string key_bytes = ReadFile(env.KeyPath(token));
  ASSERT_EQ(key_bytes.size(), 32u);
  auto id = store->request_erasure("S000001").value();
  store->WaitForErasureIdle();
  ASSERT_EQ(StatusOf(*store, id).q.state, RequestState::kPostponed);
  EXPECT_EQ(ReadFile(env.KeyPath(token)), key_bytes) << "key file still present and unchanged";
  EXPECT_EQ(store->read_current("S000001", rid).value().payload, "CGPA=9.2") << "reads still decrypt";
  ASSERT_TRUE(store->advance_clock(clock, (kJun30 - 1) - kMar10).ok());
  store->WaitForErasureIdle();
  EXPECT_TRUE(Exists(env.KeyPath(token))) << "retention_until - 1: still postponed, key present";
  ASSERT_TRUE(store->advance_clock(clock, 1).ok());
  store->WaitForErasureIdle();
  const ErasureStatus st = StatusOf(*store, id);
  EXPECT_EQ(st.q.state, RestOf(env));
  EXPECT_EQ(DayOf(st.q.authorized_at), kJun30);
  EXPECT_FALSE(Exists(env.KeyPath(token))) << "key removed in step 4";
  EXPECT_GT(st.q.key_removed_at, st.q.blocked_at);
}

TEST(T6Keys, WholeSubjectPostponedLeavesTheKeyFileByteIdentical) {
  Env env;
  SimClock clock(kJan1);
  keys::Token token{};
  std::int64_t id = 0;
  {
    TxTimeSource tx(clock);
    auto store = env.Open(clock, tx);
    ASSERT_NE(store, nullptr);
    ASSERT_TRUE(store->insert_record("S000001", kJan1, "CGPA=9.2", kJun30, 0).ok());
    ASSERT_TRUE(store->insert_record("S000001", kJan1, "NOTE", kMar31, 1).ok());
    token = store->TokenOf("S000001").value();
    ASSERT_TRUE(store->Close().ok());
  }
  ASSERT_TRUE(clock.set_day(kJun1).ok());
  const std::string key_before = ReadFile(env.KeyPath(token));
  const auto raw_before = RawDump(env.db());
  {
    TxTimeSource tx(clock);
    auto store = env.Open(clock, tx, false);
    ASSERT_NE(store, nullptr);
    id = store->request_erasure("S000001").value();
    store->WaitForErasureIdle();
    EXPECT_EQ(StatusOf(*store, id).q.state, RequestState::kPostponed);
    ASSERT_TRUE(store->Close().ok());
  }
  EXPECT_EQ(ReadFile(env.KeyPath(token)), key_before) << "no key change (T6)";
  auto raw_after = RawDump(env.db());
  raw_after["policy_state"].erase(keys::Encode(keys::RequestKey{id}).value());
  EXPECT_EQ(raw_after, raw_before) << "no version, index or policy entry change";
  EXPECT_EQ(std::filesystem::directory_iterator(env.dir.sub("keys")) == std::filesystem::directory_iterator(), false);
}

TEST(T21Keys, KeyFilePresentWhilePausedAcrossARestartAndRemovedAfterResume) {
  Env env;
  SimClock clock(kJul1);
  keys::Token token{};
  std::int64_t id = 0;
  std::uint64_t rid = 0;
  {
    TxTimeSource tx(clock);
    auto store = env.Open(clock, tx);
    ASSERT_NE(store, nullptr);
    rid = store->insert_record("S000001", kJan1, "CGPA=9.2", kJun30, 0).value();
    token = store->TokenOf("S000001").value();
    id = store->request_erasure("S000001", StopAfter::kBlock).value();
    store->WaitForErasureIdle();
    ASSERT_TRUE(StatusOf(*store, id).paused());
    EXPECT_TRUE(Exists(env.KeyPath(token))) << "the key file is still present while paused";
    EXPECT_FALSE(store->key_manager()->Cached(token)) << "dropped from the cache at step 3";
    ASSERT_TRUE(store->Close().ok());
  }
  TxTimeSource tx(clock);
  auto store = env.Open(clock, tx, false);
  ASSERT_NE(store, nullptr);
  store->WaitForErasureIdle();
  ASSERT_TRUE(StatusOf(*store, id).paused()) << "still paused after the restart";
  EXPECT_TRUE(Exists(env.KeyPath(token)));
  ExpectNoData(*store, "S000001", rid, Code::kErased, "paused after restart");
  EXPECT_EQ(store->correct("S000001", rid, kMar1, kOpenValidEnd, "x").status().code(), Code::kSubjectErasing);
  ASSERT_TRUE(store->resume_erasure(id).ok());
  store->WaitForErasureIdle();
  const ErasureStatus st = StatusOf(*store, id);
  EXPECT_EQ(st.q.state, RestOf(env)) << st.ToString();
  EXPECT_FALSE(Exists(env.KeyPath(token))) << "resume ran step 4";
  ExpectNoData(*store, "S000001", rid, Code::kNotFound, "after the tombstone");
  EXPECT_EQ(store->status_by_token(token).value().kind, TokenStatus::Kind::kErased);
  // COMPLETED (T21's last part) needs the cleanup scheduler and file check (Prompts 10-12).
}

// ------------------------------------------------------------------ T7 ----

TEST(T7, QuerySuppressionBeforeAndAfterTheTombstoneAndAcrossRestarts) {
  for (const Config& c : kConfigs) {
    SCOPED_TRACE(c.name);
    Env env(c.encrypt, c.cleanup);
    SimClock clock(kJan1);
    std::uint64_t rid = 0, other = 0;
    std::int64_t id = 0;
    keys::Token token{};
    {
      TxTimeSource tx(clock);
      auto store = env.Open(clock, tx);
      ASSERT_NE(store, nullptr);
      rid = store->insert_record("S000001", kJan1, "CGPA=9.2", kJun30, 0).value();
      other = store->insert_record("S000002", kJan1, "CGPA=7.0", kJun30, 0).value();
      ASSERT_TRUE(store->advance_clock(clock, kMar10 - kJan1).ok());
      ASSERT_TRUE(store->correct("S000001", rid, kMar1, kOpenValidEnd, "CGPA=9.5").ok());
      ASSERT_TRUE(store->advance_clock(clock, kJul1 - kMar10).ok());
      token = store->TokenOf("S000001").value();
      EXPECT_EQ(store->status_by_token(token).value().kind, TokenStatus::Kind::kActive);
      id = store->request_erasure("S000001", StopAfter::kBlock).value();
      store->WaitForErasureIdle();
      ExpectNoData(*store, "S000001", rid, Code::kErased, "blocked");
      auto ts = store->status_by_token(token).value();
      EXPECT_EQ(ts.kind, TokenStatus::Kind::kErased);
      EXPECT_EQ(ts.request_id, id);
      EXPECT_FALSE(ts.erased_at.has_value()) << "no M marker before the tombstone";
      EXPECT_EQ(store->read_current("S000002", other).value().payload, "CGPA=7.0");
      ASSERT_TRUE(store->Close().ok());
    }
    {
      TxTimeSource tx(clock);
      auto store = env.Open(clock, tx, false);
      ASSERT_NE(store, nullptr);
      ExpectNoData(*store, "S000001", rid, Code::kErased, "blocked, after restart");
      ASSERT_TRUE(store->resume_erasure(id).ok());
      store->WaitForErasureIdle();
      ExpectNoData(*store, "S000001", rid, Code::kNotFound, "tombstoned");
      auto ts = store->status_by_token(token).value();
      EXPECT_EQ(ts.kind, TokenStatus::Kind::kErased);
      ASSERT_TRUE(ts.erased_at.has_value());
      EXPECT_EQ(*ts.erased_at, StatusOf(*store, id).q.tombstoned_at);
      ASSERT_TRUE(store->Close().ok());
    }
    TxTimeSource tx(clock);
    auto store = env.Open(clock, tx, false);
    ASSERT_NE(store, nullptr);
    ExpectNoData(*store, "S000001", rid, Code::kNotFound, "tombstoned, after restart");
    EXPECT_EQ(store->status_by_token(token).value().kind, TokenStatus::Kind::kErased);
    keys::Token unknown{};
    unknown.fill(0x77);
    EXPECT_EQ(store->status_by_token(unknown).status().code(), Code::kNotFound);
    for (const auto& s : store->DumpAll().value()) EXPECT_NE(s.external_id, "S000001") << "raw scan";
    EXPECT_EQ(store->read_current("S000002", other).value().payload, "CGPA=7.0");
  }
}

// ------------------------------------------------------------------ T8 ----

struct ChildResult {
  bool killed = false;
  int exit_code = -1;
};

ChildResult RunChild(const Env& env, bool encrypt, const std::string& failpoint) {
  ChildResult r;
  const std::string bin = FL_ERASURE_CRASH_CHILD;
  const std::string db = env.db(), keys = env.dir.sub("keys"), enc = encrypt ? "1" : "0", log = env.dir.sub("log");
  const pid_t pid = ::fork();
  if (pid == 0) {
    std::vector<char*> argv = {const_cast<char*>(bin.c_str()), const_cast<char*>(db.c_str()),
                               const_cast<char*>(keys.c_str()), const_cast<char*>(enc.c_str()),
                               const_cast<char*>(failpoint.c_str()), const_cast<char*>(log.c_str()), nullptr};
    ::execv(argv[0], argv.data());
    ::_exit(127);
  }
  int st = 0;
  ::waitpid(pid, &st, 0);
  r.killed = WIFSIGNALED(st) && WTERMSIG(st) == SIGKILL;
  if (WIFEXITED(st)) r.exit_code = WEXITSTATUS(st);
  return r;
}

TEST(T8, KillAtEveryStepBoundaryThenRecoverToCompleted) {
  const char* points[] = {
      "erasure.step1.before_write", "erasure.step1.after_write",   "erasure.step2.before_write",
      "erasure.step2.after_write",  "erasure.step3.before_write",  "erasure.step3.after_write",
      "erasure.step4.before_write", "erasure.step4.after_remove",  "erasure.step4.after_write",
      "erasure.step5.before_write", "erasure.step5.after_write",  "cleanup.job_start",
      "cleanup.before_complete",    "audit.before_append",
  };
  int runs = 0;
  for (bool encrypt : {false, true}) {
    for (const char* fp : points) {
      SCOPED_TRACE(std::string(fp) + (encrypt ? " encrypt=on" : " encrypt=off"));
      Env env(encrypt);
      env.options.log_dir = env.dir.sub("log");
      const ChildResult child = RunChild(env, encrypt, fp);
      ASSERT_TRUE(child.killed) << "child exit " << child.exit_code;
      ++runs;
      SimClock clock(kJul1);
      TxTimeSource tx(clock);
      auto store = env.Open(clock, tx, false);
      ASSERT_NE(store, nullptr);
      auto before = store->ListErasureRequests().value();
      // Recovery ran step 3 inside Open where AUTHORIZED was on disk: no read returns data.
      if (!before.empty() && before[0].q.state >= RequestState::kAuthorized) {
        auto r = store->read_current("S1", 0);
        EXPECT_TRUE(r.status().code() == Code::kErased || r.status().code() == Code::kNotFound)
            << r.status().ToString();
      }
      std::int64_t id = 0;
      if (before.empty()) {
        EXPECT_STREQ(fp, "erasure.step1.before_write") << "only a kill before step 1's write loses the request";
        id = store->request_erasure("S1").value();
      } else {
        ASSERT_EQ(before.size(), 1u);
        id = before[0].request_id;
      }
      store->WaitForErasureIdle();
      const ErasureStatus st = StatusOf(*store, id);
      EXPECT_EQ(st.q.state, RestOf(env)) << st.ToString();
      for (TxTime t : {st.q.requested_at, st.q.authorized_at, st.q.blocked_at, st.q.key_removed_at, st.q.tombstoned_at}) {
        EXPECT_NE(t, kNoTxTime) << st.ToString();
      }
      EXPECT_LT(st.q.authorized_at, st.q.blocked_at);
      EXPECT_LT(st.q.blocked_at, st.q.key_removed_at);
      EXPECT_LT(st.q.key_removed_at, st.q.tombstoned_at);
      EXPECT_LT(st.q.tombstoned_at, st.q.completed_at);
      const std::string point = fp;
      const bool past_step5 = point == "erasure.step5.after_write" || point.rfind("cleanup.", 0) == 0;
      ASSERT_TRUE(store->last_file_check(id).has_value());
      EXPECT_EQ(store->last_file_check(id)->external_id_checked, !past_step5) << "D22: lost after a restart past step 5";
      auto ts = store->status_by_token(st.q.token).value();
      EXPECT_EQ(ts.kind, TokenStatus::Kind::kErased);
      EXPECT_EQ(ts.versions_erased, 4u) << "CGPA 3 versions + note 1";
      EXPECT_EQ(store->history("S1", 0).status().code(), Code::kNotFound);
      if (encrypt) { EXPECT_FALSE(Exists(env.KeyPath(st.q.token))) << "key file gone (a missing file counts as removed)"; }
      auto dump = store->DumpAll().value();
      ASSERT_EQ(dump.size(), 1u);
      EXPECT_EQ(dump[0].external_id, "S2");
      ASSERT_EQ(dump[0].records.size(), 1u);
      EXPECT_EQ(dump[0].records.begin()->second.at(0).payload, "CGPA=7.0") << "the other subject is intact";
      StoreInvariantChecker checker;
      EXPECT_TRUE(checker.Check(*store).ok());
      EXPECT_EQ(tx.last(), store->ScanMaxTxTime().value()) << "floor = last stored T after recovery";
      // The log verifies and holds every event type of the request (spec section 8).
      const VerifyResult vr = store->verify_log().value();
      EXPECT_TRUE(vr.ok()) << vr.ToString();
      std::set<EventType> want = {EventType::kErasureRequested, EventType::kErasureAuthorized,
                                  EventType::kAccessBlocked,    EventType::kTombstoned,
                                  EventType::kCleanupQueued,    EventType::kCleanupStarted,
                                  EventType::kCleanupCompleted};
      want.insert(encrypt ? EventType::kKeyRemoved : EventType::kKeyRemovalSkipped);
      std::set<EventType> have = store->audit_log()->TypesFor(id);
      EXPECT_EQ(have, want);
      if (point == "audit.before_append") {
        EXPECT_NE(ReadFile(AuditLogPath(env.dir.sub("log"))).find("\"recovered\":true"), std::string::npos)
            << "the lost ERASURE_REQUESTED came back with recovered = true";
      }
    }
  }
  std::printf("  T8 (steps 1-7): %d SIGKILL runs, every one recovered to COMPLETED\n", runs);
}

// ------------------------------------------------------------------ T9 ----

// Writers insert and correct on the subject while its erasure runs straight through. Every
// write after the block is refused; the versions a scan finds just before step 5 are
// exactly the versions acknowledged before the block. Threads = max(2, FL_JOBS)
// (the Evaluation tab says eight; ADR-8 item 7 caps threads on this laptop).
TEST(T9, ConcurrentWritersDuringAnErasure) {
  Env env;
  SimClock clock(kJul1);
  TxTimeSource tx(clock);
  auto store = env.Open(clock, tx);
  ASSERT_NE(store, nullptr);
  std::vector<std::uint64_t> rids;
  for (int i = 0; i < 3; ++i) rids.push_back(store->insert_record("S1", kJan1, "r" + std::to_string(i), kJan1, 0).value());
  const keys::Token token = store->TokenOf("S1").value();
  std::mutex ack_mu;
  std::set<std::uint64_t> acked(rids.begin(), rids.end());
  std::atomic<bool> go{false}, blocked{false}, stop{false};
  std::atomic<int> bad{0}, refused{0}, accepted{0};
  std::set<std::uint64_t> scanned;
  std::atomic<int> scans{0};
  failpoint::ArmCallback("erasure.step3.after_write", [&](std::int64_t) { blocked = true; });
  failpoint::ArmCallback("erasure.step5.before_write", [&](std::int64_t) {
    // Just before the tombstone, with the subject lock held: every stored version id.
    // Raw scan of the subject's version keys (the key is already gone in step 4, so no
    // decrypting read; version ids are in the keys).
    const keys::KeyRange range = keys::VersionRange(token);
    rocksdb::ReadOptions ro;
    rocksdb::Slice upper(range.end);
    ro.iterate_upper_bound = &upper;
    std::unique_ptr<rocksdb::Iterator> it(store->db().raw()->NewIterator(ro, store->db().versions()));
    for (it->Seek(range.start); it->Valid(); it->Next()) {
      auto vk = keys::DecodeVersionKey(std::string_view(it->key().data(), it->key().size()));
      if (!vk.ok()) {
        ADD_FAILURE() << vk.status().ToString();
        return;
      }
      scanned.insert(vk.value().version_id);
    }
    ++scans;
  });
  const unsigned threads = testing::ConcurrencyThreads();
  std::vector<std::thread> pool;
  for (unsigned w = 0; w < threads; ++w) {
    pool.emplace_back([&, w] {
      while (!go) std::this_thread::yield();
      for (int i = 0; !stop && i < 1000000; ++i) {
        const bool after = blocked.load();
        if ((i + static_cast<int>(w)) % 3 == 0) {
          auto r = store->insert_record("S1", kJan1, "n", kJan1, 0);
          if (r.ok()) {
            // OK only before the block, or on a NEW subject after the tombstone (D5).
            if (after && store->TokenOf("S1").ok() && store->TokenOf("S1").value() == token) ++bad;
            if (store->TokenOf("S1").ok() && store->TokenOf("S1").value() != token) { stop = true; continue; }
            std::lock_guard<std::mutex> g(ack_mu);
            acked.insert(r.value());
            ++accepted;
          } else if (r.status().code() == Code::kSubjectErasing) {
            ++refused;
          } else {
            ++bad;
          }
        } else {
          auto r = store->correct("S1", rids[static_cast<std::size_t>(i) % rids.size()], kJan1 + i % 300, kOpenValidEnd, "c");
          if (r.ok()) {
            if (after) ++bad;
            std::lock_guard<std::mutex> g(ack_mu);
            acked.insert(r.value().begin(), r.value().end());
            ++accepted;
          } else if (r.status().code() == Code::kSubjectErasing || r.status().code() == Code::kNotFound) {
            ++refused;
          } else {
            ++bad;
          }
        }
      }
    });
  }
  std::thread requester([&] {
    while (!go) std::this_thread::yield();
    while (accepted.load() < 20) std::this_thread::yield();
    auto id = store->request_erasure("S1");
    EXPECT_TRUE(id.ok());
    store->WaitForErasureIdle();
    stop = true;
  });
  go = true;
  for (auto& t : pool) t.join();
  requester.join();
  failpoint::DisarmAll();
  std::printf("  T9: %u writers, %d accepted, %d refused\n", threads, accepted.load(), refused.load());
  EXPECT_EQ(bad.load(), 0);
  EXPECT_GT(refused.load(), 0);
  ASSERT_EQ(scans.load(), 1);
  // Acknowledged versions of the OLD subject: ids whose T is below the block.
  const auto req = store->ListErasureRequests().value();
  ASSERT_EQ(req.size(), 1u);
  std::set<std::uint64_t> acked_before;
  for (std::uint64_t vid : acked) {
    if (static_cast<TxTime>(vid >> 8) < req[0].q.blocked_at) acked_before.insert(vid);
  }
  // Closed versions are in the scan too (correct rewrites tx_end but keeps the id), and
  // every closed id was itself acknowledged earlier.
  EXPECT_EQ(scanned, acked_before) << "scan just before step 5 == versions acknowledged before the block";
}

// ----------------------------------------------------------------- T10 ----

TEST(T10, AfterStepFourTheKeyIsGoneAndAnEarlierCiphertextCannotBeDecrypted) {
  for (const Config& c : kConfigs) {
    if (!c.encrypt) continue;  // B and D only
    SCOPED_TRACE(c.name);
    Env env(true, c.cleanup);
    SimClock clock(kJul1);
    TxTimeSource tx(clock);
    auto store = env.Open(clock, tx);
    ASSERT_NE(store, nullptr);
    auto rid = store->insert_record("S1", kJan1, "CGPA=9.2", kJan1, 0).value();
    ASSERT_TRUE(store->insert_record("S2", kJan1, "x", kJan1, 0).ok());
    const keys::Token token = store->TokenOf("S1").value();
    // A ciphertext copy captured before the erasure, straight from RocksDB.
    std::string raw;
    ASSERT_TRUE(store->db().raw()->Get(rocksdb::ReadOptions(), store->db().versions(),
                                       keys::Encode(keys::VersionKey{token, rid, rid}).value(), &raw).ok());
    const values::SealedPayload copy = values::DecodeVersionValue(raw).value().sealed;
    ASSERT_EQ(AesGcmCodec(*store->key_manager()).Open(token, rid, rid, copy).value(), "CGPA=9.2");
    std::atomic<int> checked{0};
    failpoint::ArmCallback("erasure.step4.after_write", [&](std::int64_t) {
      KeyManager& km = *store->key_manager();
      EXPECT_FALSE(Exists(env.KeyPath(token))) << "file absent";
      EXPECT_FALSE(km.Cached(token)) << "cache empty for the subject";
      EXPECT_EQ(km.Get(token).status().code(), Code::kNotFound) << "lookup fails";
      EXPECT_FALSE(AesGcmCodec(km).Open(token, rid, rid, copy).ok()) << "copy cannot be decrypted";
      ++checked;
    });
    ASSERT_TRUE(store->request_erasure("S1").ok());
    store->WaitForErasureIdle();
    failpoint::DisarmAll();
    EXPECT_EQ(checked.load(), 1);
    EXPECT_FALSE(store->key_manager()->Get(token).ok());
    // A fresh Key Manager on the same directory has nothing either.
    auto again = KeyManager::Open(env.dir.sub("keys")).value();
    EXPECT_FALSE(AesGcmCodec(*again).Open(token, rid, rid, copy).ok());
  }
}

// Configurations A and C have no key: step 4 records KEY_REMOVED (skipped) and step 5 runs.
TEST(ConfigsAC, StepFourIsSkippedWithoutKeys) {
  for (const Config& c : kConfigs) {
    if (c.encrypt) continue;
    SCOPED_TRACE(c.name);
    Env env(false, c.cleanup);
    SimClock clock(kJul1);
    TxTimeSource tx(clock);
    auto store = env.Open(clock, tx);
    ASSERT_NE(store, nullptr);
    ASSERT_EQ(store->key_manager(), nullptr);
    ASSERT_TRUE(store->insert_record("S1", kJan1, "a", kJan1, 0).ok());
    auto id = store->request_erasure("S1").value();
    store->WaitForErasureIdle();
    const ErasureStatus st = StatusOf(*store, id);
    EXPECT_EQ(st.q.state, RestOf(env));
    EXPECT_NE(st.q.key_removed_at, kNoTxTime);
    EXPECT_FALSE(Exists(env.dir.sub("keys"))) << "no key store at all";
  }
}

// ----------------------------------------------------------------- T18 ----

TEST(T18, ReRegistrationAfterErasureGetsANewTokenAndKey) {
  Env env;
  SimClock clock(kJul1);
  TxTimeSource tx(clock);
  auto store = env.Open(clock, tx);
  ASSERT_NE(store, nullptr);
  ASSERT_TRUE(store->insert_record("S000001", kJan1, "CGPA=9.2", kJan1, 0).ok());
  const keys::Token old_token = store->TokenOf("S000001").value();
  auto id = store->request_erasure("S000001").value();
  store->WaitForErasureIdle();
  ASSERT_EQ(StatusOf(*store, id).q.state, RestOf(env));
  auto rid = store->insert_record("S000001", kJul1, "CGPA=8.1", kJul1 + 30, 0);
  ASSERT_TRUE(rid.ok()) << rid.status().ToString();
  const keys::Token new_token = store->TokenOf("S000001").value();
  EXPECT_NE(new_token, old_token) << "new token";
  EXPECT_TRUE(Exists(env.KeyPath(new_token))) << "new key";
  EXPECT_FALSE(Exists(env.KeyPath(old_token)));
  EXPECT_EQ(store->status_by_token(old_token).value().kind, TokenStatus::Kind::kErased) << "old token still ERASED";
  EXPECT_EQ(store->status_by_token(new_token).value().kind, TokenStatus::Kind::kActive);
  EXPECT_EQ(store->read_current("S000001", rid.value()).value().payload, "CGPA=8.1") << "new data readable";
  auto dump = store->DumpAll().value();
  ASSERT_EQ(dump.size(), 1u);
  EXPECT_EQ(dump[0].records.size(), 1u) << "never linked to the erased data";
  EXPECT_EQ(dump[0].s.created_tx, static_cast<TxTime>(rid.value() >> 8));
  // The new subject can be erased on its own; the old request stays as it is.
  auto id2 = store->request_erasure("S000001").value();
  EXPECT_NE(id2, id);
}

// ------------------------------------------------------- step 5 tombstone ----

TEST(Step5, TombstoneRemovesEveryRangeOfTheSubjectAndWritesTheMarker) {
  for (const Config& c : kConfigs) {
    SCOPED_TRACE(c.name);
    Env env(c.encrypt, c.cleanup);
    SimClock clock(kJul1);
    std::int64_t id = 0;
    keys::Token token{};
    std::map<std::string, std::map<std::string, std::string>> before;
    {
      TxTimeSource tx(clock);
      auto store = env.Open(clock, tx);
      ASSERT_NE(store, nullptr);
      auto a = store->insert_record("S1", kJan1, "CGPA=9.2", kJan1, 0).value();
      ASSERT_TRUE(store->insert_record("S1", kJan1, "NOTE", kJan1, 1).ok());
      ASSERT_TRUE(store->correct("S1", a, kMar1, kOpenValidEnd, "CGPA=9.5").ok());
      auto h = store->place_hold("S1", HoldScope::kRecord, a).value();
      ASSERT_TRUE(store->release_hold(h).ok());
      ASSERT_TRUE(store->insert_record("S2", kJan1, "OTHER", kJan1, 0).ok());
      token = store->TokenOf("S1").value();
      ASSERT_TRUE(store->Close().ok());
    }
    before = RawDump(env.db());
    {
      TxTimeSource tx(clock);
      auto store = env.Open(clock, tx, false);
      id = store->request_erasure("S1").value();
      store->WaitForErasureIdle();
      ASSERT_EQ(StatusOf(*store, id).q.state, RestOf(env));
      ASSERT_TRUE(store->Close().ok());
    }
    auto after = RawDump(env.db());
    const std::string tok(reinterpret_cast<const char*>(token.data()), token.size());
    auto has_token = [&](const std::string& key) { return key.find(tok) != std::string::npos; };
    for (const auto& [k, v] : after["versions"]) EXPECT_FALSE(has_token(k)) << "versions range deleted";
    for (const auto& [k, v] : after["subject_index"]) {
      EXPECT_FALSE(has_token(k)) << "V and S deleted";
      EXPECT_NE(k, "ES1") << "E deleted";
    }
    std::set<char> policy_prefixes;
    for (const auto& [k, v] : after["policy_state"]) {
      if (has_token(k)) policy_prefixes.insert(k[0]);
    }
    EXPECT_EQ(policy_prefixes, (std::set<char>{'X'})) << "only the X entry (Q is keyed by request_id) keeps the token";
    ASSERT_EQ(after["audit_meta"].size(), 1u);
    const auto m = values::DecodeErasedMarkerValue(after["audit_meta"].begin()->second).value();
    EXPECT_EQ(m.token, token);
    EXPECT_EQ(m.request_id, id);
    EXPECT_EQ(m.versions_erased, 4u);
    for (const auto& [cf, kv] : after) {
      for (const auto& [k, v] : kv) {
        EXPECT_EQ(k.find("S1"), std::string::npos) << cf << ": external ID gone";
        EXPECT_EQ(v.find("S1"), std::string::npos) << cf << ": external ID gone";
      }
    }
    // The other subject's entries are byte-identical.
    for (const auto& [cf, kv] : before) {
      for (const auto& [k, v] : kv) {
        if (has_token(k) || k == "ES1") continue;
        auto it = after[cf].find(k);
        ASSERT_NE(it, after[cf].end()) << cf;
        EXPECT_EQ(it->second, v) << cf;
      }
    }
  }
}

}  // namespace
}  // namespace forgetlsm
