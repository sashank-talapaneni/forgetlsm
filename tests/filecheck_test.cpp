// File check, inspect_files, background polling (P6a, Prompt 12; spec section 7, D15,
// D21, D22; ADR-14, ADR-16). T11 cleanup verified independently, T12 failed cleanup is
// visible, T13 a snapshot blocks completion.
#include <gtest/gtest.h>
#include <rocksdb/db.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <thread>
#include <vector>

#include "engine/failpoint.h"
#include "engine/store.h"
#include "test_util.h"

namespace forgetlsm {
namespace {

using testing::TempDir;
using values::RequestState;

const Day kJan1 = DayFromCivil(2027, 1, 1);
const Day kJul1 = DayFromCivil(2027, 7, 1);
const std::string kCanary = "CANARY-7f3a9c21e5b04d6aa1c8e2f9";  // 32 bytes (spec section 7)

struct Config {
  const char* name;
  bool encrypt;
  CleanupMode cleanup;
};
const Config kConfigs[] = {{"A", false, CleanupMode::kBackground},
                           {"B", true, CleanupMode::kBackground},
                           {"C", false, CleanupMode::kPrioritized},
                           {"D", true, CleanupMode::kPrioritized}};

struct Env {
  Env(bool encrypt, CleanupMode cleanup) : dir("fc"), clock(kJul1), tx(clock) {
    options.encrypt = encrypt;
    if (encrypt) options.keys_dir = dir.sub("keys");
    options.cleanup = cleanup;
    options.log_dir = dir.sub("log");
    options.cleanup_retry_ms = 20;
    options.real_time_us = [] { return std::int64_t{1'800'000'000'000'000}; };
  }
  void Open() {
    auto s = Store::Open(dir.sub("db"), true, clock, tx, nullptr, options);
    ASSERT_TRUE(s.ok()) << s.status().ToString();
    store = std::move(s).value();
  }
  std::string db() const { return dir.sub("db"); }
  TempDir dir;
  SimClock clock;
  TxTimeSource tx;
  StoreOptions options;
  std::unique_ptr<Store> store;
};

// Hits of `needle` in every file of the database directory, by file name.
std::map<std::string, int> ScanDir(const std::string& dir, const std::string& needle) {
  std::map<std::string, int> hits;
  for (const auto& e : std::filesystem::recursive_directory_iterator(dir)) {
    if (!e.is_regular_file()) continue;
    std::ifstream f(e.path(), std::ios::binary);
    const std::string bytes((std::istreambuf_iterator<char>(f)), {});
    int n = 0;
    for (std::size_t p = bytes.find(needle); p != std::string::npos; p = bytes.find(needle, p + 1)) ++n;
    if (n > 0) hits[e.path().filename().string()] = n;
  }
  return hits;
}
bool Managed(const std::string& name) {  // D21: live SST and WAL files
  auto ends = [&](const char* s) {
    const std::string x(s);
    return name.size() >= x.size() && name.compare(name.size() - x.size(), x.size(), x) == 0;
  };
  return ends(".sst") || ends(".log");
}

// The subject's fingerprint (spec section 7): the canary in plaintext configurations, the
// first 32 bytes of one stored ciphertext in encrypted ones.
std::string Fingerprint(Store& store, const std::string& ext, std::uint64_t rid, bool encrypt) {
  if (!encrypt) return kCanary;
  const keys::Token token = store.TokenOf(ext).value();
  std::string raw;
  EXPECT_TRUE(store.db().raw()->Get(rocksdb::ReadOptions(), store.db().versions(),
                                    keys::Encode(keys::VersionKey{token, rid, rid}).value(), &raw).ok());
  const values::SealedPayload sealed = values::DecodeVersionValue(raw).value().sealed;
  EXPECT_GE(sealed.ciphertext.size(), 32u);
  return sealed.ciphertext.substr(0, 32);
}

// A, B: RocksDB's own flushes and compactions under continuing traffic; the engine only
// polls the file check (one PollFileChecks round per 2,000 operations). New records of
// existing subjects: every insert writes versions, V, S and R, so every cleaned column
// family gets traffic. Returns the operations run (at most 3,000,000).
std::uint64_t TrafficUntilCompleted(Store& s, std::int64_t id,
                                    const std::vector<std::pair<std::string, std::uint64_t>>& others) {
  const std::string pad(200, 'p');
  std::uint64_t ops = 0;
  while (s.erasure_status(id).value().q.state != RequestState::kCompleted && ops < 3'000'000) {
    for (int i = 0; i < 2000; ++i, ++ops) {
      const std::string& ext = others[ops % others.size()].first;
      if (!s.insert_record(ext, kJan1, pad, kJan1 + static_cast<Day>(ops % 90), 0).ok()) {
        ADD_FAILURE() << "traffic insert failed";
        return ops;
      }
    }
    (void)s.PollFileChecks();
  }
  return ops;
}

// ----------------------------------------------------------------- T11 ----

TEST(T11, AfterCompletedNoManagedFileHoldsTheSubjectsFingerprint) {
  for (const Config& c : kConfigs) {
    SCOPED_TRACE(c.name);
    Env env(c.encrypt, c.cleanup);
    env.Open();
    Store& s = *env.store;
    // The subject: several records with the canary in every payload, flushed to SSTs too.
    std::uint64_t first = 0;
    for (int i = 0; i < 20; ++i) {
      auto r = s.insert_record("SUBJECT-ERASE-0001", kJan1, kCanary + " cgpa=9." + std::to_string(i), kJan1, 0);
      ASSERT_TRUE(r.ok());
      if (i == 0) first = r.value();
    }
    ASSERT_TRUE(s.correct("SUBJECT-ERASE-0001", first, kJan1 + 30, kOpenValidEnd, kCanary + " cgpa=9.5").ok());
    const std::string fp = Fingerprint(s, "SUBJECT-ERASE-0001", first, c.encrypt);
    // Other subjects for the continuing traffic.
    std::vector<std::pair<std::string, std::uint64_t>> others;
    for (int i = 0; i < 32; ++i) {
      const std::string ext = "SUBJECT-OTHER-" + std::to_string(1000 + i);
      others.push_back({ext, s.insert_record(ext, kJan1, "x", kJan1, 0).value()});
    }
    for (auto* cf : {s.db().versions(), s.db().subject_index(), s.db().policy_state()}) {
      ASSERT_TRUE(s.db().raw()->Flush(rocksdb::FlushOptions(), cf).ok());
    }
    ASSERT_FALSE(ScanDir(env.db(), fp).empty()) << "the fingerprint is on disk before the erasure";
    auto id = s.request_erasure("SUBJECT-ERASE-0001").value();
    s.WaitForErasureIdle();
    std::uint64_t traffic_ops = 0;
    const auto t0 = std::chrono::steady_clock::now();
    if (c.cleanup == CleanupMode::kBackground) traffic_ops = TrafficUntilCompleted(s, id, others);
    const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    const ErasureStatus st = s.erasure_status(id).value();
    ASSERT_EQ(st.q.state, RequestState::kCompleted) << st.ToString();
    auto fc = s.last_file_check(id);
    ASSERT_TRUE(fc.has_value());
    EXPECT_TRUE(fc->passed());
    EXPECT_EQ(fc->hits, 0u);
    // Independent verification: search every file in the database directory.
    const auto hits = ScanDir(env.db(), fp);
    for (const auto& [name, n] : hits) EXPECT_FALSE(Managed(name)) << name << ": " << n << " hit(s)";
    std::printf("  T11 %s: COMPLETED after %llu traffic ops (%.1f s); fingerprint hits in managed files: 0; "
                "in other files: %zu\n",
                c.name, static_cast<unsigned long long>(traffic_ops), secs, hits.size());
    EXPECT_TRUE(s.verify_log().value().ok());
  }
}

// ----------------------------------------------------------------- T12 ----

TEST(T12, SkippedCompactionFailsTheCheckAndIsLogged) {
  for (const Config& c : kConfigs) {
    if (c.cleanup != CleanupMode::kPrioritized) continue;  // the failpoint skips the job's compaction
    SCOPED_TRACE(c.name);
    Env env(c.encrypt, c.cleanup);
    env.Open();
    Store& s = *env.store;
    ASSERT_TRUE(s.insert_record("SUBJECT-ERASE-0001", kJan1, kCanary, kJan1, 0).ok());
    ASSERT_TRUE(s.db().raw()->Flush(rocksdb::FlushOptions(), s.db().versions()).ok());
    failpoint::ArmError("cleanup.skip_compaction", Status::Error("skip"));
    auto id = s.request_erasure("SUBJECT-ERASE-0001").value();
    for (int i = 0; i < 2000 && s.erasure_status(id).value().q.attempt < 2; ++i) {
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    const ErasureStatus st = s.erasure_status(id).value();
    EXPECT_EQ(st.q.state, RequestState::kCleanupPending);
    auto fc = s.last_file_check(id);
    ASSERT_TRUE(fc.has_value());
    EXPECT_TRUE(fc->outcome == FileCheckOutcome::kSstHits || fc->outcome == FileCheckOutcome::kWalHits)
        << fc->ToString();
    EXPECT_GT(fc->hits, 0u);
    // inspect_files reports the same without changing state.
    const FileCheckResult in = s.inspect_files(st.q.token);
    EXPECT_FALSE(in.passed());
    EXPECT_GT(in.hits, 0u);
    EXPECT_EQ(s.erasure_status(id).value().q.state, RequestState::kCleanupPending);
    failpoint::DisarmAll();
    s.WaitForErasureIdle();
    const std::string log = [&] {
      std::ifstream f(AuditLogPath(env.dir.sub("log")));
      return std::string((std::istreambuf_iterator<char>(f)), {});
    }();
    EXPECT_NE(log.find("\"event_type\":\"CLEANUP_CHECK_FAILED\""), std::string::npos);
    EXPECT_EQ(s.erasure_status(id).value().q.state, RequestState::kCompleted) << "the real cleanup then passes";
  }
}

TEST(T12, BackgroundPollFailsUntilRocksDbCleansUpAndCountsNoAttempt) {
  Env env(false, CleanupMode::kBackground);
  env.Open();
  Store& s = *env.store;
  ASSERT_TRUE(s.insert_record("SUBJECT-ERASE-0001", kJan1, kCanary, kJan1, 0).ok());
  auto id = s.request_erasure("SUBJECT-ERASE-0001").value();
  s.WaitForErasureIdle();
  EXPECT_EQ(s.PollFileChecks(), 0);
  EXPECT_EQ(s.PollFileChecks(), 0);
  const ErasureStatus st = s.erasure_status(id).value();
  EXPECT_EQ(st.q.state, RequestState::kCleanupPending);
  EXPECT_EQ(st.q.attempt, 0u) << "a failed poll is not an attempt (ADR-16)";
  EXPECT_EQ(s.last_file_check(id)->outcome, FileCheckOutcome::kWalHits) << "no flush in A/B: the WAL still has it";
  EXPECT_EQ(s.cleanup_stats().compact_range_calls, 0u) << "the check never flushes or compacts";
}

// ----------------------------------------------------------------- T13 ----

TEST(T13, AnOpenSnapshotBlocksCompletionUntilReleased) {
  for (const Config& c : kConfigs) {
    if (c.cleanup != CleanupMode::kPrioritized) continue;
    SCOPED_TRACE(c.name);
    Env env(c.encrypt, c.cleanup);
    env.Open();
    Store& s = *env.store;
    ASSERT_TRUE(s.insert_record("SUBJECT-ERASE-0001", kJan1, kCanary, kJan1, 0).ok());
    const rocksdb::Snapshot* snap = s.db().raw()->GetSnapshot();
    auto id = s.request_erasure("SUBJECT-ERASE-0001").value();
    for (int i = 0; i < 2000 && s.erasure_status(id).value().q.attempt < 2; ++i) {
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    EXPECT_EQ(s.erasure_status(id).value().q.state, RequestState::kCleanupPending);
    auto fc = s.last_file_check(id);
    ASSERT_TRUE(fc.has_value());
    EXPECT_EQ(fc->outcome, FileCheckOutcome::kSnapshotOpen) << fc->ToString();
    s.db().raw()->ReleaseSnapshot(snap);
    s.WaitForErasureIdle();
    EXPECT_EQ(s.erasure_status(id).value().q.state, RequestState::kCompleted);
    EXPECT_TRUE(s.last_file_check(id)->passed());
  }
}

TEST(FileCheck, CheckpointDirectoryBlocksCompletion) {
  Env env(false, CleanupMode::kPrioritized);
  env.Open();
  Store& s = *env.store;
  ASSERT_TRUE(s.insert_record("SUBJECT-ERASE-0001", kJan1, kCanary, kJan1, 0).ok());
  std::filesystem::create_directory(env.db() + "/checkpoint-1");
  auto id = s.request_erasure("SUBJECT-ERASE-0001").value();
  for (int i = 0; i < 2000 && s.erasure_status(id).value().q.attempt < 1; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  EXPECT_EQ(s.last_file_check(id)->outcome, FileCheckOutcome::kCheckpointPresent);
  std::filesystem::remove(env.db() + "/checkpoint-1");
  s.WaitForErasureIdle();
  EXPECT_EQ(s.erasure_status(id).value().q.state, RequestState::kCompleted);
}

TEST(FileCheck, InspectFilesBeforeErasureFindsTheSubjectAndChangesNothing) {
  Env env(true, CleanupMode::kPrioritized);
  env.Open();
  Store& s = *env.store;
  ASSERT_TRUE(s.insert_record("SUBJECT-ERASE-0001", kJan1, kCanary, kJan1, 0).ok());
  ASSERT_TRUE(s.db().raw()->Flush(rocksdb::FlushOptions(), s.db().versions()).ok());
  const keys::Token token = s.TokenOf("SUBJECT-ERASE-0001").value();
  const FileCheckResult r = s.inspect_files(token);
  EXPECT_EQ(r.outcome, FileCheckOutcome::kSstHits) << r.ToString();
  EXPECT_FALSE(r.external_id_checked) << "no request: the engine does not know an external ID for the token";
  EXPECT_TRUE(s.ListErasureRequests().value().empty());
  keys::Token other{};
  other.fill(0x42);
  EXPECT_EQ(s.inspect_files(other).outcome, FileCheckOutcome::kPass) << "an unknown token has no data";
}

TEST(FileCheck, RealTimePollerChecksPendingRequestsOnItsOwn) {
  Env env(false, CleanupMode::kBackground);
  env.options.filecheck_poll_ms = 10;  // opt-in (serve and fl_bench use 1000)
  env.Open();
  Store& s = *env.store;
  ASSERT_TRUE(s.insert_record("SUBJECT-ERASE-0001", kJan1, kCanary, kJan1, 0).ok());
  auto id = s.request_erasure("SUBJECT-ERASE-0001").value();
  s.WaitForErasureIdle();
  for (int i = 0; i < 1000 && !s.last_file_check(id).has_value(); ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  ASSERT_TRUE(s.last_file_check(id).has_value()) << "the poller ran the check without being called";
  EXPECT_EQ(s.cleanup_stats().start_order, (std::vector<std::int64_t>{id})) << "CLEANUP_STARTED once";
}

// ADR-17 item 1: reads that start after the block commit never hold up completion, even
// when one of them is open at every moment.
TEST(T13, SteadyReadsStartedAfterTheBlockDoNotDelayCompletion) {
  for (const Config& c : kConfigs) {
    if (c.cleanup != CleanupMode::kPrioritized) continue;
    SCOPED_TRACE(c.name);
    Env env(c.encrypt, c.cleanup);
    env.Open();
    Store& s = *env.store;
    ASSERT_TRUE(s.insert_record("SUBJECT-ERASE-0001", kJan1, kCanary, kJan1, 0).ok());
    const auto other = s.insert_record("SUBJECT-OTHER-0001", kJan1, "x", kJan1, 0).value();
    auto id = s.request_erasure("SUBJECT-ERASE-0001", StopAfter::kBlock).value();
    s.WaitForErasureIdle();
    ASSERT_TRUE(s.erasure_status(id).value().paused());
    std::atomic<bool> stop{false};
    std::atomic<long> reads{0}, open_seen{0};
    std::vector<std::thread> readers;
    for (unsigned t = 0; t < std::max(2u, testing::ConcurrencyThreads()); ++t) {
      readers.emplace_back([&, t] {
        while (!stop) {
          auto r = t % 2 == 0 ? s.read_current("SUBJECT-OTHER-0001", other).status()
                              : s.history("SUBJECT-ERASE-0001", 0).status();
          EXPECT_TRUE(r.ok() || r.code() == Code::kErased || r.code() == Code::kNotFound) << r.ToString();
          ++reads;
          std::uint64_t n = 0;
          if (s.db().raw()->GetIntProperty(rocksdb::DB::Properties::kNumSnapshots, &n) && n > 0) ++open_seen;
        }
      });
    }
    while (reads < 200) std::this_thread::yield();
    const auto t0 = std::chrono::steady_clock::now();
    ASSERT_TRUE(s.resume_erasure(id).ok());
    for (int i = 0; i < 5000 && s.erasure_status(id).value().q.state != RequestState::kCompleted; ++i) {
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    const RequestState state = s.erasure_status(id).value().q.state;
    stop = true;
    for (auto& r : readers) r.join();
    EXPECT_EQ(state, RequestState::kCompleted) << s.last_file_check(id)->ToString();
    EXPECT_EQ(s.erasure_status(id).value().q.attempt, 0u) << "passed at the first check; " << [&] {
      std::ifstream f(env.dir.sub("log") + "/log/audit.jsonl");
      std::string line, out;
      while (std::getline(f, line)) if (line.find("CHECK_FAILED") != std::string::npos) out += line + "\n";
      return out;
    }();
    EXPECT_GT(open_seen.load(), 0) << "snapshots were open while the check ran";
    std::printf("  T13 %s: %ld reads (snapshot open in %ld samples), COMPLETED %.2f s after resume\n", c.name,
                reads.load(), open_seen.load(), secs);
  }
}

// ----------------------------------------------------------------- T17 ----

std::map<std::string, std::map<std::string, std::string>> DumpCfs(const std::string& path) {
  std::map<std::string, std::map<std::string, std::string>> out;
  std::vector<std::string> names;
  EXPECT_TRUE(rocksdb::DB::ListColumnFamilies(rocksdb::DBOptions(), path, &names).ok());
  std::vector<rocksdb::ColumnFamilyDescriptor> cfs;
  for (const auto& n : names) cfs.emplace_back(n, rocksdb::ColumnFamilyOptions());
  std::vector<rocksdb::ColumnFamilyHandle*> handles;
  rocksdb::DB* db = nullptr;
  EXPECT_TRUE(rocksdb::DB::OpenForReadOnly(rocksdb::DBOptions(), path, cfs, &handles, &db).ok());
  if (db == nullptr) return out;
  for (std::size_t i = 0; i < handles.size(); ++i) {
    std::unique_ptr<rocksdb::Iterator> it(db->NewIterator(rocksdb::ReadOptions(), handles[i]));
    for (it->SeekToFirst(); it->Valid(); it->Next()) out[names[i]][it->key().ToString()] = it->value().ToString();
  }
  for (auto* h : handles) db->DestroyColumnFamilyHandle(h);
  delete db;
  return out;
}

std::string BigEndian(std::uint64_t v) {
  std::string b(8, '\0');
  for (int i = 7; i >= 0; --i, v >>= 8) b[static_cast<std::size_t>(i)] = static_cast<char>(v & 0xFF);
  return b;
}

// After COMPLETED: the M entry has exactly the four D11 fields; the external ID and the
// record_ids appear nowhere; the token appears only in X, Q, M and log events.
TEST(T17, MarkerContentAndWhereTheTokenMayStillAppear) {
  for (const Config& c : kConfigs) {
    SCOPED_TRACE(c.name);
    Env env(c.encrypt, c.cleanup);
    env.Open();
    Store& s = *env.store;
    const std::string ext = "SUBJECT-ERASE-0001";
    std::vector<std::uint64_t> rids;
    for (int i = 0; i < 3; ++i) rids.push_back(s.insert_record(ext, kJan1, kCanary + std::to_string(i), kJan1, i % 2).value());
    ASSERT_TRUE(s.correct(ext, rids[0], kJan1 + 40, kOpenValidEnd, kCanary + "fix").ok());
    auto hold = s.place_hold(ext, values::HoldScope::kRecord, rids[1]).value();
    ASSERT_TRUE(s.release_hold(hold).ok());
    const keys::Token token = s.TokenOf(ext).value();
    std::vector<std::pair<std::string, std::uint64_t>> others;
    for (int i = 0; i < 32; ++i) {
      const std::string o = "SUBJECT-OTHER-" + std::to_string(1000 + i);
      others.push_back({o, s.insert_record(o, kJan1, "x", kJan1, 0).value()});
    }
    auto id = s.request_erasure(ext).value();
    s.WaitForErasureIdle();
    if (c.cleanup == CleanupMode::kBackground) (void)TrafficUntilCompleted(s, id, others);
    const ErasureStatus st = s.erasure_status(id).value();
    ASSERT_EQ(st.q.state, RequestState::kCompleted);
    ASSERT_TRUE(s.Close().ok());
    env.store.reset();

    const std::string tok(reinterpret_cast<const char*>(token.data()), token.size());
    const auto dump = DumpCfs(env.db());
    // The M entry: exactly 40 bytes = token, request_id, erased_at, versions_erased (D11).
    const auto& meta = dump.at("audit_meta");
    ASSERT_EQ(meta.size(), 1u);
    const auto& [mkey, mval] = *meta.begin();
    EXPECT_EQ(mkey, keys::Encode(keys::ErasedMarkerKey{token}).value());
    ASSERT_EQ(mval.size(), values::kErasedMarkerValueSize);
    ASSERT_EQ(mval.size(), 16u + 8u + 8u + 8u) << "exactly the four fields";
    const auto m = values::DecodeErasedMarkerValue(mval).value();
    EXPECT_EQ(m.token, token);
    EXPECT_EQ(m.request_id, id);
    EXPECT_EQ(m.erased_at, st.q.tombstoned_at);
    EXPECT_EQ(m.versions_erased, 5u) << "3 inserts + a correction that split one interval into 2";
    // Where the token, external ID and record_ids appear.
    int token_places = 0;
    for (const auto& [cf, kv] : dump) {
      for (const auto& [k, v] : kv) {
        EXPECT_EQ(k.find(ext), std::string::npos) << cf;
        EXPECT_EQ(v.find(ext), std::string::npos) << cf;
        for (std::uint64_t r : rids) {
          EXPECT_EQ(k.find(BigEndian(r)), std::string::npos) << cf << ": record_id in a key";
          EXPECT_EQ(v.find(BigEndian(r)), std::string::npos) << cf << ": record_id in a value";
        }
        const bool in_key = k.find(tok) != std::string::npos, in_val = v.find(tok) != std::string::npos;
        if (!in_key && !in_val) continue;
        ++token_places;
        const bool x = cf == "policy_state" && k[0] == keys::kBlockedPrefix && in_key;
        const bool q = cf == "policy_state" && k[0] == keys::kRequestPrefix && in_val && !in_key;
        const bool mm = cf == "audit_meta";
        EXPECT_TRUE(x || q || mm) << cf << " key prefix '" << k[0] << "'";
      }
    }
    EXPECT_EQ(token_places, 3) << "X, Q and M";
    // The audit log: the token only as the token field of events; no external ID or record_id.
    std::ifstream lf(AuditLogPath(env.dir.sub("log")));
    const std::string log((std::istreambuf_iterator<char>(lf)), {});
    EXPECT_EQ(log.find(ext), std::string::npos);
    EXPECT_EQ(log.find(tok), std::string::npos) << "never as raw bytes";
    for (std::uint64_t r : rids) EXPECT_EQ(log.find(std::to_string(r)), std::string::npos) << "record_id " << r;
    const std::string hex = keys::TokenHex(token);
    std::size_t n = 0;
    for (std::size_t p = log.find(hex); p != std::string::npos; p = log.find(hex, p + 1)) {
      EXPECT_EQ(log.compare(p - 9, 9, "\"token\":\""), 0) << "only in the token field";
      ++n;
    }
    EXPECT_GE(n, 10u);
  }
}

}  // namespace
}  // namespace forgetlsm
