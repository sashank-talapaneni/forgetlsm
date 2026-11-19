// Audit log (P5b, Prompt 11; spec section 8, D16; ADR-15). T14 tampering; events of every
// step with their details; no payloads, external IDs or record_ids in the log; the crash
// rule (missing events appended with recovered = true).
#include "engine/audit.h"

#include <gtest/gtest.h>
#include <openssl/evp.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <functional>
#include <thread>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <vector>

#include "engine/failpoint.h"
#include "engine/json.h"
#include "engine/store.h"
#include <rocksdb/db.h>
#include "test_util.h"

namespace forgetlsm {
namespace {

using testing::TempDir;
using values::HoldScope;
using values::RequestState;

const Day kJan1 = DayFromCivil(2027, 1, 1);
const Day kMar1 = DayFromCivil(2027, 3, 1);
const Day kMar10 = DayFromCivil(2027, 3, 10);
const Day kJun30 = DayFromCivil(2027, 6, 30);
const Day kJul1 = DayFromCivil(2027, 7, 1);
constexpr std::int64_t kReal = 1'800'000'000'000'000;

std::string Slurp(const std::string& p) {
  std::ifstream f(p, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(f), {});
}
void Spit(const std::string& p, const std::string& s) { std::ofstream(p, std::ios::binary | std::ios::trunc) << s; }

std::vector<std::string> Lines(const std::string& text) {
  std::vector<std::string> out;
  std::istringstream in(text);
  for (std::string l; std::getline(in, l);) out.push_back(l);
  return out;
}
std::string Join(const std::vector<std::string>& lines) {
  std::string s;
  for (const auto& l : lines) s += l + "\n";
  return s;
}

struct Event {
  std::uint64_t seq;
  std::string type;
  std::int64_t request_id;
  std::string token;
  json::Value details;
};
std::vector<Event> Events(const std::string& log_dir) {
  std::vector<Event> out;
  for (const std::string& l : Lines(Slurp(AuditLogPath(log_dir)))) {
    auto v = json::Parse(l).value();
    out.push_back({static_cast<std::uint64_t>(v.find("seq")->as_int64().value()), v.find("event_type")->as_string(),
                   v.find("request_id")->as_int64().value(), v.find("token")->as_string(), *v.find("details")});
  }
  return out;
}
std::vector<std::string> TypesOf(const std::vector<Event>& es, std::int64_t request_id) {
  std::vector<std::string> out;
  for (const Event& e : es) {
    if (e.request_id == request_id) out.push_back(e.type);
  }
  return out;
}

struct Env {
  explicit Env(bool encrypt = true) : dir("au"), clock(kJan1), tx(clock) {
    options.encrypt = encrypt;
    if (encrypt) options.keys_dir = dir.sub("keys");
    options.log_dir = dir.sub("log");
    options.real_time_us = [] { return kReal; };
  }
  void Open(bool create = true) {
    auto s = Store::Open(dir.sub("db"), create, clock, tx, nullptr, options);
    ASSERT_TRUE(s.ok()) << s.status().ToString();
    store = std::move(s).value();
  }
  std::string log() const { return dir.sub("log"); }
  TempDir dir;
  SimClock clock;
  TxTimeSource tx;
  StoreOptions options;
  std::unique_ptr<Store> store;
};

// The demo dataset (CLAUDE.md demo contract) through COMPLETED: holds, a retention change,
// one postponement, authorization, cleanup. Returns the request_id.
std::int64_t DemoRun(Env& env) {
  env.Open();
  Store& s = *env.store;
  auto cgpa = s.insert_record("S000001", kJan1, "CGPA=9.2", kJun30, 0).value();
  EXPECT_TRUE(s.insert_record("S000001", kJan1, "NOTE=advisory", DayFromCivil(2027, 3, 31), 1).ok());
  EXPECT_TRUE(s.advance_clock(env.clock, kMar10 - kJan1).ok());
  EXPECT_TRUE(s.correct("S000001", cgpa, kMar1, kOpenValidEnd, "CGPA=9.5").ok());
  auto h = s.place_hold("S000001", HoldScope::kRecord, cgpa).value();
  EXPECT_TRUE(s.set_retention("S000001", cgpa, DayFromCivil(2027, 6, 1)).ok());
  auto id = s.request_erasure("S000001").value();
  s.WaitForErasureIdle();
  EXPECT_EQ(s.erasure_status(id).value().q.state, RequestState::kPostponed);
  EXPECT_TRUE(s.release_hold(h).ok());
  s.WaitForErasureIdle();  // the recheck after the release: retention only, recheck 2027-06-01
  EXPECT_TRUE(s.advance_clock(env.clock, kJul1 - kMar10).ok());
  s.WaitForErasureIdle();
  EXPECT_EQ(s.erasure_status(id).value().q.state, RequestState::kCompleted);
  return id;
}

// ------------------------------------------------------------ events ----

TEST(Audit, EveryStepWritesItsEventWithTheSpecDetails) {
  Env env;
  const std::int64_t id = DemoRun(env);
  const auto es = Events(env.log());
  EXPECT_EQ(TypesOf(es, id), (std::vector<std::string>{"ERASURE_REQUESTED", "ERASURE_POSTPONED", "ERASURE_POSTPONED",
                                                       "ERASURE_AUTHORIZED", "ACCESS_BLOCKED", "KEY_REMOVED",
                                                       "TOMBSTONED", "CLEANUP_QUEUED", "CLEANUP_STARTED",
                                                       "CLEANUP_COMPLETED"}))
      << "the hold release changes the reasons (second ERASURE_POSTPONED)";
  EXPECT_EQ(TypesOf(es, 0), (std::vector<std::string>{"HOLD_PLACED", "RETENTION_CHANGED", "HOLD_RELEASED"}));
  for (std::size_t i = 0; i < es.size(); ++i) EXPECT_EQ(es[i].seq, i + 1);
  const keys::Token token = env.store->erasure_status(id).value().q.token;
  for (const Event& e : es) EXPECT_EQ(e.token, keys::TokenHex(token)) << "the only identifier is the token";
  auto find = [&](const std::string& t) {
    for (const Event& e : es) {
      if (e.type == t) return e.details;
    }
    return json::Value();
  };
  std::vector<std::string> postponed;
  for (const Event& e : es) {
    if (e.type == "ERASURE_POSTPONED") postponed.push_back(json::Canonical(e.details));
  }
  EXPECT_EQ(postponed, (std::vector<std::string>{
                           "{\"HOLD_ACTIVE\":1,\"RETENTION_ACTIVE\":2,\"recheck_day\":null}",  // a hold: no recheck day
                           "{\"HOLD_ACTIVE\":0,\"RETENTION_ACTIVE\":2,\"recheck_day\":\"2027-06-01\"}"}));
  EXPECT_EQ(json::Canonical(find("ERASURE_AUTHORIZED")), "{\"deadline\":" + std::to_string(kReal + 5'000'000) + "}");
  EXPECT_EQ(json::Canonical(find("ERASURE_REQUESTED")), "{}");
  EXPECT_EQ(json::Canonical(find("TOMBSTONED")), "{\"versions_erased\":4}");
  EXPECT_EQ(json::Canonical(find("CLEANUP_QUEUED")), "{\"deadline\":" + std::to_string(kReal + 5'000'000) + "}");
  EXPECT_EQ(json::Canonical(find("CLEANUP_STARTED")), "{\"attempt\":0}");
  EXPECT_EQ(json::Canonical(find("HOLD_PLACED")), "{\"scope\":\"RECORD\"}");
  EXPECT_EQ(json::Canonical(find("RETENTION_CHANGED")), "{\"retention_until\":\"2027-06-01\"}");
  const json::Value done = find("CLEANUP_COMPLETED");
  EXPECT_EQ(done.find("hits")->number_lexeme(), "0");
  EXPECT_TRUE(done.find("external_id_checked")->as_bool());
  EXPECT_GT(done.find("files_scanned")->as_int64().value(), 0);
  for (const char* k : {"duration_us", "entries_scanned"}) EXPECT_NE(done.find(k), nullptr) << k;
  EXPECT_EQ(env.store->verify_log().value().ToString(), "OK events=" + std::to_string(es.size()));
}

TEST(Audit, NoPayloadExternalIdOrRecordIdInTheLog) {
  Env env(false);
  const std::int64_t id = DemoRun(env);
  const std::string text = Slurp(AuditLogPath(env.log())) + Slurp(AuditCheckpointPath(env.log()));
  for (const char* s : {"S000001", "CGPA", "NOTE", "9.2", "9.5", "advisory"}) {
    EXPECT_EQ(text.find(s), std::string::npos) << s;
  }
  (void)id;
}

TEST(Audit, CancelAndKeySkipAndCheckFailedAndDeadlineMissedEvents) {
  Env env(false);  // configuration C: KEY_REMOVAL_SKIPPED
  std::atomic<std::int64_t> now{kReal};  // read by the worker threads
  env.options.real_time_us = [&] { return now.load(); };
  env.options.cleanup_retry_ms = 20;
  env.Open();
  Store& s = *env.store;
  ASSERT_TRUE(s.insert_record("SUBJECT-P-0001", kJan1, "x", kJun30, 0).ok());
  auto p = s.request_erasure("SUBJECT-P-0001").value();
  s.WaitForErasureIdle();
  ASSERT_TRUE(s.cancel_erasure(p).ok());
  ASSERT_TRUE(s.insert_record("SUBJECT-Q-0001", kJan1, "y", kJan1, 0).ok());
  ASSERT_TRUE(s.db().raw()->Flush(rocksdb::FlushOptions(), s.db().versions()).ok());
  failpoint::ArmError("cleanup.skip_compaction", Status::Error("skip"), 1);  // one failed check
  s.SetCleanupPaused(true);
  auto q = s.request_erasure("SUBJECT-Q-0001").value();
  for (int i = 0; i < 1000 && s.erasure_status(q).value().q.state != RequestState::kCleanupPending; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  now = kReal + 9'000'000;  // 4 s late
  s.SetCleanupPaused(false);
  s.WaitForErasureIdle();
  failpoint::DisarmAll();
  const auto es = Events(env.log());
  EXPECT_EQ(TypesOf(es, p), (std::vector<std::string>{"ERASURE_REQUESTED", "ERASURE_POSTPONED", "ERASURE_CANCELLED"}));
  EXPECT_EQ(TypesOf(es, q),
            (std::vector<std::string>{"ERASURE_REQUESTED", "ERASURE_AUTHORIZED", "ACCESS_BLOCKED", "KEY_REMOVAL_SKIPPED",
                                      "TOMBSTONED", "CLEANUP_QUEUED", "CLEANUP_STARTED", "CLEANUP_CHECK_FAILED",
                                      "CLEANUP_STARTED", "DEADLINE_MISSED", "CLEANUP_COMPLETED"}));
  for (const Event& e : es) {
    if (e.type == "CLEANUP_CHECK_FAILED") {
      EXPECT_EQ(e.details.find("attempt")->number_lexeme(), "1");
      const std::string reason = e.details.find("reason")->as_string();
      EXPECT_TRUE(reason == "SST_HITS" || reason == "WAL_HITS") << reason;
    }
    if (e.type == "DEADLINE_MISSED") { EXPECT_EQ(json::Canonical(e.details), "{\"lateness_us\":4000000}"); }
  }
  EXPECT_TRUE(s.verify_log().value().ok());
}

// --------------------------------------------------------- crash rule ----

TEST(Audit, MissingEventIsAppendedWithRecoveredTrueOnOpen) {
  Env env;
  env.clock.set_day(kJul1).ok();
  env.Open();
  ASSERT_TRUE(env.store->insert_record("S000001", kJan1, "CGPA=9.2", kJan1, 0).ok());
  // ERASURE_REQUESTED is lost, as if the process died between step 1's write and its event.
  failpoint::ArmError("audit.before_append", Status::Error("lost"), 1);
  auto id = env.store->request_erasure("S000001").value();
  env.store->WaitForErasureIdle();
  failpoint::DisarmAll();
  EXPECT_EQ(TypesOf(Events(env.log()), id).front(), "ERASURE_AUTHORIZED") << "REQUESTED was lost";
  ASSERT_TRUE(env.store->Close().ok());
  env.store.reset();
  env.Open(false);
  env.store->WaitForErasureIdle();
  const auto es = Events(env.log());
  int recovered = 0;
  for (const Event& e : es) {
    if (e.request_id != id) continue;
    const json::Value* r = e.details.find("recovered");
    if (r != nullptr) {
      EXPECT_TRUE(r->as_bool());
      EXPECT_EQ(e.type, "ERASURE_REQUESTED");
      ++recovered;
    }
  }
  EXPECT_EQ(recovered, 1) << "exactly the missing event, once";
  const auto types = TypesOf(es, id);
  for (const char* t : {"ERASURE_REQUESTED", "ERASURE_AUTHORIZED", "ACCESS_BLOCKED", "KEY_REMOVED", "TOMBSTONED",
                        "CLEANUP_QUEUED", "CLEANUP_STARTED", "CLEANUP_COMPLETED"}) {
    EXPECT_NE(std::find(types.begin(), types.end(), t), types.end()) << t;
  }
  EXPECT_TRUE(env.store->verify_log().value().ok());
  // A second open appends nothing more.
  const std::size_t before = es.size();
  env.store.reset();
  env.Open(false);
  EXPECT_EQ(Events(env.log()).size(), before);
}

TEST(Audit, LogDirectoryMustBeOutsideTheDatabase) {
  TempDir dir("au");
  SimClock clock(kJan1);
  TxTimeSource tx(clock);
  StoreOptions o;
  o.log_dir = dir.sub("db") + "/log";
  EXPECT_FALSE(Store::Open(dir.sub("db"), true, clock, tx, nullptr, o).ok());
  StoreOptions none;
  auto s = Store::Open(dir.sub("db2"), true, clock, tx, nullptr, none);
  ASSERT_TRUE(s.ok());
  EXPECT_EQ(s.value()->verify_log().status().code(), Code::kNotFound);
}

// ---------------------------------------------------------------- T14 ----

// A copy of the log directory with one change; returns verify_log on it.
VerifyResult Tampered(const std::string& src, const std::string& dst,
                      const std::function<void(std::vector<std::string>&)>& edit) {
  std::filesystem::remove_all(dst);
  std::filesystem::copy(src, dst, std::filesystem::copy_options::recursive);
  auto lines = Lines(Slurp(AuditLogPath(dst)));
  edit(lines);
  Spit(AuditLogPath(dst), Join(lines));
  return VerifyLog(dst);
}

// Re-serialises an event line with a new seq / prev_hash and a correct hash.
std::string Rechain(const std::string& line, std::uint64_t seq, const Hash& prev, Hash* out) {
  auto v = json::Parse(line).value();
  AuditEvent e;
  e.seq = seq;
  e.real_time = v.find("real_time")->as_int64().value();
  EXPECT_TRUE(EventTypeFromName(v.find("event_type")->as_string(), &e.type));
  e.request_id = v.find("request_id")->as_int64().value();
  const std::string th = v.find("token")->as_string();
  for (std::size_t i = 0; i < 16; ++i) e.token[i] = static_cast<std::uint8_t>(std::stoi(th.substr(2 * i, 2), nullptr, 16));
  e.details = *v.find("details");
  e.prev_hash = prev;
  e.hash = ChainHash(prev, e);
  *out = e.hash;
  return EventLine(e);
}
Hash HashOf(const std::string& line) {
  const std::string h = json::Parse(line).value().find("hash")->as_string();
  Hash out{};
  for (std::size_t i = 0; i < 32; ++i) out[i] = static_cast<std::uint8_t>(std::stoi(h.substr(2 * i, 2), nullptr, 16));
  return out;
}

TEST(T14, UntouchedLogVerifiesAndEachTamperIsReportedWithTheFirstBadSeq) {
  Env env;
  (void)DemoRun(env);
  env.store.reset();
  const std::string src = env.log();
  const VerifyResult clean = VerifyLog(src);
  ASSERT_TRUE(clean.ok()) << clean.ToString();
  const std::uint64_t n = clean.events;
  ASSERT_GE(n, 10u);
  const std::string dst = env.dir.sub("tampered");

  // Edit one byte: a digit of event 3's real_time.
  VerifyResult r = Tampered(src, dst, [](std::vector<std::string>& l) {
    const std::size_t p = l[2].find("\"real_time\":") + 13;
    l[2][p] = l[2][p] == '1' ? '2' : '1';
  });
  EXPECT_EQ(r.outcome, VerifyOutcome::kHashMismatch) << r.ToString();
  EXPECT_EQ(r.seq, 3u);

  // Delete a middle event (seq 5).
  r = Tampered(src, dst, [](std::vector<std::string>& l) { l.erase(l.begin() + 4); });
  EXPECT_EQ(r.outcome, VerifyOutcome::kChainBreak) << r.ToString();
  EXPECT_EQ(r.seq, 6u);

  // Swap two events (4 and 5).
  r = Tampered(src, dst, [](std::vector<std::string>& l) { std::swap(l[3], l[4]); });
  EXPECT_EQ(r.outcome, VerifyOutcome::kChainBreak) << r.ToString();
  EXPECT_EQ(r.seq, 5u);

  // Truncate the tail (drop the last event).
  r = Tampered(src, dst, [](std::vector<std::string>& l) { l.pop_back(); });
  EXPECT_EQ(r.outcome, VerifyOutcome::kCheckpointMismatch) << r.ToString();
  EXPECT_EQ(r.seq, n);

  // Append a forged event with a correct chain: only the checkpoint catches it.
  r = Tampered(src, dst, [&](std::vector<std::string>& l) {
    Hash h{};
    l.push_back(Rechain(l.back(), n + 1, HashOf(l.back()), &h));
  });
  EXPECT_EQ(r.outcome, VerifyOutcome::kCheckpointMismatch) << r.ToString();
  EXPECT_EQ(r.seq, n + 1);

  // Append a forged event with a wrong hash (a copy of the last line with a new seq).
  r = Tampered(src, dst, [&](std::vector<std::string>& l) {
    std::string f = l.back();
    const std::string from = "\"seq\":" + std::to_string(n) + ",";
    f.replace(f.find(from), from.size(), "\"seq\":" + std::to_string(n + 1) + ",");
    l.push_back(f);
  });
  EXPECT_EQ(r.outcome, VerifyOutcome::kHashMismatch) << r.ToString();
  EXPECT_EQ(r.seq, n + 1);

  // Delete event 3 and re-chain everything after it (seq kept): SEQ_GAP at the missing seq.
  r = Tampered(src, dst, [&](std::vector<std::string>& l) {
    l.erase(l.begin() + 2);
    Hash prev = HashOf(l[1]);
    for (std::size_t i = 2; i < l.size(); ++i) {
      const std::uint64_t seq = static_cast<std::uint64_t>(json::Parse(l[i]).value().find("seq")->as_int64().value());
      l[i] = Rechain(l[i], seq, prev, &prev);
    }
  });
  EXPECT_EQ(r.outcome, VerifyOutcome::kSeqGap) << r.ToString();
  EXPECT_EQ(r.seq, 3u);

  // A line that is not an event.
  r = Tampered(src, dst, [](std::vector<std::string>& l) { l[6] = "{\"seq\": 7"; });
  EXPECT_EQ(r.outcome, VerifyOutcome::kMalformed) << r.ToString();
  EXPECT_EQ(r.seq, 7u);

  // The checkpoint replaced (tail replaced): same seq, other hash.
  std::filesystem::remove_all(dst);
  std::filesystem::copy(src, dst, std::filesystem::copy_options::recursive);
  Spit(AuditCheckpointPath(dst), std::to_string(n) + " " + std::string(64, 'a') + "\n");
  r = VerifyLog(dst);
  EXPECT_EQ(r.outcome, VerifyOutcome::kCheckpointMismatch) << r.ToString();
  EXPECT_EQ(r.seq, n);

  EXPECT_TRUE(VerifyLog(src).ok()) << "the original is untouched";
  std::printf("  T14: %llu events; edit, delete, swap, truncate, forged x2, re-chained gap, malformed, checkpoint\n",
              static_cast<unsigned long long>(n));
}

TEST(T14, ChainContinuesAcrossRestartsAndEmptyLogVerifies) {
  TempDir dir("au");
  EXPECT_TRUE(VerifyLog(dir.sub("nothing")).ok()) << "no log, no checkpoint: OK with 0 events";
  Env env;
  (void)DemoRun(env);
  const auto n1 = env.store->audit_log()->last_seq();
  env.store.reset();
  env.Open(false);
  ASSERT_TRUE(env.store->insert_record("S000002", kJan1, "x", kJan1, 0).ok());
  ASSERT_TRUE(env.store->place_hold("S000002", HoldScope::kSubject, 0).ok());
  EXPECT_EQ(env.store->audit_log()->last_seq(), n1 + 1);
  EXPECT_TRUE(env.store->verify_log().value().ok());
}

// Known answer: the hash is SHA-256(prev_hash || canonical bytes) with the byte layout of
// spec section 8, built here by hand (independent of CanonicalEventBytes).
TEST(Audit, HashFollowsSpecSectionEightByteForByte) {
  AuditEvent e;
  e.seq = 0x0102030405060708ull;
  e.real_time = 1'800'000'000'000'000;
  e.type = EventType::kTombstoned;  // code 7
  e.request_id = 1'804'636'800'000'003;
  for (std::size_t i = 0; i < 16; ++i) e.token[i] = static_cast<std::uint8_t>(0xA0 + i);
  e.details = json::Parse("{\"versions_erased\": 4}").value();
  for (std::size_t i = 0; i < 32; ++i) e.prev_hash[i] = static_cast<std::uint8_t>(i);
  std::string bytes(reinterpret_cast<const char*>(e.prev_hash.data()), 32);
  auto le = [&](std::uint64_t v, int n) {
    for (int i = 0; i < n; ++i) bytes.push_back(static_cast<char>((v >> (8 * i)) & 0xFF));
  };
  le(e.seq, 8);
  le(static_cast<std::uint64_t>(e.real_time), 8);
  bytes.push_back(7);
  le(static_cast<std::uint64_t>(e.request_id), 8);
  bytes.append(reinterpret_cast<const char*>(e.token.data()), 16);
  const std::string details = "{\"versions_erased\":4}";  // sorted keys, no whitespace
  le(details.size(), 4);
  bytes += details;
  Hash want{};
  unsigned int len = 0;
  ASSERT_EQ(EVP_Digest(bytes.data(), bytes.size(), want.data(), &len, EVP_sha256(), nullptr), 1);
  EXPECT_EQ(HashHex(ChainHash(e.prev_hash, e)), HashHex(want));
  EXPECT_EQ(CanonicalEventBytes(e), bytes.substr(32));
  // The first event of a real log chains from 32 zero bytes (D16).
  Env env;
  env.Open();
  ASSERT_TRUE(env.store->insert_record("S000001", kJan1, "x", kJun30, 0).ok());
  ASSERT_TRUE(env.store->place_hold("S000001", HoldScope::kSubject, 0).ok());
  const auto line = Lines(Slurp(AuditLogPath(env.log()))).at(0);
  EXPECT_NE(line.find("\"prev_hash\":\"" + std::string(64, '0') + "\""), std::string::npos) << line;
}

}  // namespace
}  // namespace forgetlsm
