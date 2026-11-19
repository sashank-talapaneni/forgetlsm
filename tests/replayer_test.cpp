// The trace replayer (src/bench/replayer.h) and T15.
//
// T15 (docs/evaluation.md): replay one trace with one seed twice through the test
// harness's replayer (the same code fl_bench reuses): identical read outputs and request
// states. Per ADR-9 item 2 both replays use the deterministic mode (every line in seq
// order on one thread) and are compared byte for byte: every operation's status and
// result (ids, versions, payloads, transaction times) and the whole final state. Request
// states join when erasure exists (P3-P5).
#include "bench/replayer.h"

#include <gtest/gtest.h>

#include <cstdio>
#include <fstream>
#include <map>
#include <sstream>
#include <string>

#include "engine/invariants.h"
#include "engine/store.h"
#include "state_text.h"
#include "test_util.h"
#include "trace_gen.h"

namespace forgetlsm {
namespace {

using bench::OpRecord;
using bench::ParseTrace;
using bench::ReplayOptions;
using bench::Trace;
using bench::TraceOpKind;
using testing::StateText;
using testing::TempDir;

const Day kJan1 = DayFromCivil(2027, 1, 1);

Result<Trace> ParseText(const std::string& text) {
  std::istringstream in(text);
  return ParseTrace(in);
}

struct ReplayRun {
  std::vector<OpRecord> records;
  std::string state;
  std::string error;
};

ReplayRun Replay(const Trace& trace, const ReplayOptions& options, const std::string& tag) {
  ReplayRun out;
  TempDir dir(tag);
  SimClock clock(kJan1);
  TxTimeSource tx(clock);
  StoreOptions so;
  so.real_time_us = [] { return std::int64_t{1'800'000'000'000'000}; };  // deterministic deadlines
  so.log_dir = dir.sub("log");  // audit log: real_time is injected, so it is deterministic too
  auto store = Store::Open(dir.sub("db"), true, clock, tx, nullptr, so);
  if (!store.ok()) {
    out.error = store.status().ToString();
    return out;
  }
  bench::Replayer replayer(*store.value(), clock);
  auto r = replayer.Run(trace, options);
  if (!r.ok()) {
    out.error = r.status().ToString();
    return out;
  }
  out.records = std::move(r).value();
  store.value()->WaitForErasureIdle();
  out.state = StateText(*store.value());
  // Request states (T15): every Q entry, all fields.
  for (const ErasureStatus& q : store.value()->ListErasureRequests().value()) out.state += q.ToString() + "\n";
  StoreInvariantChecker checker;
  Status inv = checker.Check(*store.value());
  if (!inv.ok()) out.error = "I1-I4: " + inv.ToString();
  return out;
}

// --------------------------------------------------------------- T15 ----

TEST(T15, SameTraceSameSeedReplaysIdentically) {
  auto trace = ParseText(testing::GenerateTrace(15));
  ASSERT_TRUE(trace.ok()) << trace.status().ToString();
  ReplayOptions det;
  det.deterministic = true;
  ReplayRun a = Replay(trace.value(), det, "t15a");
  ReplayRun b = Replay(trace.value(), det, "t15b");
  ASSERT_TRUE(a.error.empty()) << a.error;
  ASSERT_TRUE(b.error.empty()) << b.error;
  ASSERT_EQ(a.records.size(), trace.value().ops.size());
  ASSERT_EQ(a.records.size(), b.records.size());
  std::map<std::string, int> by_status;
  int reads = 0;
  for (std::size_t i = 0; i < a.records.size(); ++i) {
    const OpRecord& x = a.records[i];
    ASSERT_EQ(x.seq, i + 1);
    ASSERT_EQ(x.output, b.records[i].output) << "seq " << x.seq << " (" << bench::TraceOpName(x.kind) << ")";
    ++by_status[std::string(bench::TraceOpName(x.kind)) + " " + CodeName(x.status)];
    if (x.kind != TraceOpKind::kInsertRecord && x.kind != TraceOpKind::kCorrect &&
        x.kind != TraceOpKind::kAdvanceClock) {
      ++reads;
    }
    // Every write in this trace is valid; reads may find nothing (NOT_FOUND).
    if (x.kind == TraceOpKind::kInsertRecord || x.kind == TraceOpKind::kCorrect ||
        x.kind == TraceOpKind::kAdvanceClock) {
      EXPECT_EQ(x.status, Code::kOk) << x.output;
    } else {
      EXPECT_TRUE(x.status == Code::kOk || x.status == Code::kNotFound) << x.output;
    }
  }
  EXPECT_EQ(a.state, b.state);
  EXPECT_GT(a.state.size(), 10000u);
  std::printf("T15: %zu lines (%d reads) replayed twice in deterministic mode: every output and the final state "
              "identical;", a.records.size(), reads);
  for (const auto& [k, n] : by_status) std::printf(" %s=%d", k.c_str(), n);
  std::printf("\n");
}

// The comparison is sensitive: another seed gives other payload filler and outputs.
TEST(T15, AnotherSeedGivesDifferentOutputs) {
  ReplayOptions det;
  det.deterministic = true;
  auto t1 = ParseText(testing::GenerateTrace(15));
  auto t2 = ParseText(testing::GenerateTrace(16));
  ASSERT_TRUE(t1.ok() && t2.ok());
  ReplayRun a = Replay(t1.value(), det, "t15c");
  ReplayRun b = Replay(t2.value(), det, "t15d");
  ASSERT_TRUE(a.error.empty() && b.error.empty());
  EXPECT_NE(a.state, b.state);
}

// ----------------------------------------------------- multi-threaded ----

TEST(Replayer, MultiThreadedReplayKeepsInvariantsAndTimesEveryOperation) {
  auto trace = ParseText(testing::GenerateTrace(7));
  ASSERT_TRUE(trace.ok());
  EXPECT_EQ(trace.value().threads, 4);
  ReplayOptions opt;
  opt.max_threads = testing::FlJobs();
  ReplayRun r = Replay(trace.value(), opt, "mt");
  ASSERT_TRUE(r.error.empty()) << r.error;
  ASSERT_EQ(r.records.size(), trace.value().ops.size());
  for (const OpRecord& x : r.records) {
    if (x.kind == TraceOpKind::kInsertRecord || x.kind == TraceOpKind::kCorrect) {
      EXPECT_EQ(x.status, Code::kOk) << "seq " << x.seq << ": " << x.output;
    }
    EXPECT_GE(x.latency_us, 0);
    EXPECT_GE(x.start_us, 0);
  }
  TempDir dir("csv");
  ASSERT_TRUE(bench::WriteLatencyCsv(dir.sub("lat.csv"), r.records).ok());
  std::ifstream in(dir.sub("lat.csv"));
  std::string header, row;
  std::getline(in, header);
  EXPECT_EQ(header, "seq,thread,op,start_us,latency_us,status");
  std::getline(in, row);
  EXPECT_EQ(row.rfind("1,", 0), 0u) << row;
  int rows = 1;
  while (std::getline(in, row)) ++rows;
  EXPECT_EQ(rows, static_cast<int>(r.records.size()));
}

// ------------------------------------------- the spec section 4 example ----

TEST(Replayer, WorkedExampleTraceReproducesSpecSection4) {
  auto trace = bench::ParseTraceFile(FL_TEST_DATA "/worked_example.jsonl");
  ASSERT_TRUE(trace.ok()) << trace.status().ToString();
  ReplayOptions det;
  det.deterministic = true;
  ReplayRun r = Replay(trace.value(), det, "we");
  ASSERT_TRUE(r.error.empty()) << r.error;
  ASSERT_EQ(r.records.size(), 6u);
  // Line 5: v Mar 5 as known on Mar 6 -> 9.2; line 6: as known on Mar 11 -> 9.5.
  EXPECT_NE(r.records[4].output.find("\"value\":9.2}"), std::string::npos) << r.records[4].output;
  EXPECT_EQ(r.records[4].output.find("9.5"), std::string::npos) << r.records[4].output;
  EXPECT_NE(r.records[5].output.find("\"value\":9.5}"), std::string::npos) << r.records[5].output;
  // History holds the three versions of the spec table.
  auto h = r.records[3].output;
  int versions = 0;
  for (std::size_t p = h.find("; "); p != std::string::npos; p = h.find("; ", p + 1)) ++versions;
  EXPECT_EQ(versions, 3) << h;
}

// ------------------------------------------------------------ payload ----

TEST(Replayer, PayloadFollowsAdr9) {
  const std::string json = R"({"field":"cgpa","value":9.2})";
  const std::string p = bench::BuildPayload(42, 7, json, 256, false);
  EXPECT_EQ(p.size(), 256u);
  EXPECT_EQ(p.substr(0, json.size()), json);
  EXPECT_EQ(p.find_first_not_of("0123456789abcdef", json.size()), std::string::npos);
  EXPECT_EQ(p, bench::BuildPayload(42, 7, json, 256, false));
  EXPECT_NE(p, bench::BuildPayload(42, 8, json, 256, false));
  EXPECT_NE(p, bench::BuildPayload(43, 7, json, 256, false));
  const std::string c = bench::BuildPayload(42, 7, json, 256, true);
  EXPECT_EQ(c.size(), 256u);
  EXPECT_EQ(c.substr(0, 8), "FLCANARY");
  EXPECT_EQ(c.substr(8, 24).find_first_not_of("0123456789abcdef"), std::string::npos);
  EXPECT_EQ(c.substr(32, json.size()), json);
  // Longer than payload_size: kept whole, no filler.
  EXPECT_EQ(bench::BuildPayload(1, 1, json, 4, false), json);
  // Canonical JSON: key order in the trace does not matter.
  auto t1 = ParseText("{\"trace_header\":{\"version\":1,\"seed\":5}}\n"
                      "{\"seq\":1,\"phase\":\"load\",\"thread\":0,\"op\":\"insert_record\",\"args\":{\"external_id\":\"S1\","
                      "\"valid_from\":\"2027-01-01\",\"retention_until\":\"2027-06-30\",\"policy_class\":0,"
                      "\"payload\":{\"b\":1, \"a\":2}}}\n");
  auto t2 = ParseText("{\"trace_header\":{\"version\":1,\"seed\":5}}\n"
                      "{\"seq\":1,\"phase\":\"load\",\"thread\":0,\"op\":\"insert_record\",\"args\":{\"external_id\":\"S1\","
                      "\"valid_from\":\"2027-01-01\",\"retention_until\":\"2027-06-30\",\"policy_class\":0,"
                      "\"payload\":{\"a\":2,\"b\":1}}}\n");
  ASSERT_TRUE(t1.ok() && t2.ok()) << t1.status().ToString();
  EXPECT_EQ(t1.value().ops[0].payload, t2.value().ops[0].payload);
  EXPECT_EQ(t1.value().ops[0].payload.substr(0, 13), R"({"a":2,"b":1})");
}

// ADR-17 item 3: every version of a canary record carries the record's canary; other
// records' corrections carry none.
TEST(Replayer, CorrectionsOfACanaryRecordCarryItsCanary) {
  const std::string h = "{\"trace_header\":{\"version\":1,\"seed\":9}}\n";
  auto ins = [](int seq, const char* ext, bool canary) {
    return "{\"seq\":" + std::to_string(seq) + ",\"phase\":\"load\",\"thread\":0,\"op\":\"insert_record\",\"args\":{"
           "\"external_id\":\"" + ext + "\",\"valid_from\":\"2027-01-01\",\"retention_until\":\"2027-06-30\","
           "\"policy_class\":0,\"payload\":{\"v\":1}" + (canary ? ",\"canary\":true" : "") + "}}\n";
  };
  auto cor = [](int seq, const char* ext, int ref) {
    return "{\"seq\":" + std::to_string(seq) + ",\"phase\":\"load\",\"thread\":0,\"op\":\"correct\",\"args\":{"
           "\"external_id\":\"" + ext + "\",\"record_ref\":" + std::to_string(ref) +
           ",\"valid_from\":\"2027-02-01\",\"payload\":{\"v\":2}}}\n";
  };
  auto t = ParseText(h + ins(1, "S1", true) + ins(2, "S2", false) + cor(3, "S1", 1) + cor(4, "S2", 2) + cor(5, "S1", 1));
  ASSERT_TRUE(t.ok()) << t.status().ToString();
  const auto& ops = t.value().ops;
  const std::string canary = ops[0].payload.substr(0, 32);
  ASSERT_EQ(canary.substr(0, 8), "FLCANARY");
  EXPECT_EQ(ops[0].canary, canary);
  for (int i : {2, 4}) {
    EXPECT_EQ(ops[static_cast<std::size_t>(i)].payload.substr(0, 32), canary) << "seq " << i + 1;
    EXPECT_EQ(ops[static_cast<std::size_t>(i)].payload.substr(32, 7), "{\"v\":2}");
    EXPECT_EQ(ops[static_cast<std::size_t>(i)].payload.size(), 256u);
  }
  EXPECT_NE(ops[2].payload, ops[4].payload) << "own filler per line";
  EXPECT_TRUE(ops[1].canary.empty());
  EXPECT_EQ(ops[3].payload.find("FLCANARY"), std::string::npos);
  EXPECT_EQ(ops[3].payload.substr(0, 7), "{\"v\":2}");
}

// ---------------------------------------------------- malformed traces ----

const std::string kHeader = "{\"trace_header\": {\"version\": 1, \"seed\": 9}}\n";
const std::string kInsert =
    "{\"seq\": 1, \"phase\": \"load\", \"thread\": 0, \"op\": \"insert_record\", \"args\": {\"external_id\": "
    "\"S000001\", \"valid_from\": \"2027-01-01\", \"retention_until\": \"2027-06-30\", \"policy_class\": 0, "
    "\"payload\": {\"v\": 1}}}\n";

std::string Line2(const std::string& phase, int thread, const std::string& op, const std::string& args) {
  return "{\"seq\": 2, \"phase\": \"" + phase + "\", \"thread\": " + std::to_string(thread) + ", \"op\": \"" + op +
         "\", \"args\": {" + args + "}}\n";
}

TEST(Replayer, AcceptsAValidTwoLineTrace) {
  auto t = ParseText(kHeader + kInsert + Line2("load", 0, "history", "\"external_id\": \"S000001\", \"record_ref\": 1"));
  ASSERT_TRUE(t.ok()) << t.status().ToString();
  EXPECT_EQ(t.value().seed, 9u);
  EXPECT_EQ(t.value().ops.size(), 2u);
}

TEST(Replayer, RejectsMalformedLinesWithTheLineNumber) {
  const std::string h = "\"external_id\": \"S000001\", \"record_ref\": 1";
  struct Case {
    std::string text;
    std::string expect;
  };
  const std::vector<Case> cases = {
      {"", "trace line 1: empty trace"},
      {"{\"seq\": 1}\n", "trace line 1: the first line must be"},
      {"{\"trace_header\": {\"version\": 2, \"seed\": 1}}\n", "trace line 1: trace_header.version"},
      {"{\"trace_header\": {\"version\": 1}}\n", "trace line 1: trace_header.seed missing"},
      {kHeader + "not json\n", "trace line 2: json: offset 0"},
      {kHeader + "\n", "trace line 2: blank line"},
      {kHeader + kInsert + "{\"seq\": 3, \"phase\": \"load\", \"thread\": 0, \"op\": \"history\", \"args\": {" + h +
           "}}\n",
       "trace line 3: seq 3, expected 2"},
      {kHeader + kInsert + Line2("lunch", 0, "history", h), "trace line 3: phase must be load, warmup or measure"},
      {kHeader + kInsert + Line2("load", -1, "history", h), "trace line 3: thread must be in"},
      {kHeader + kInsert + Line2("load", 0, "frobnicate", h), "trace line 3: unknown op \"frobnicate\""},
      {kHeader + kInsert + Line2("load", 0, "inspect_files", "\"subject_ref\": 2"),
       "trace line 3: inspect_files: subject_ref 2 must name an earlier line"},
      {kHeader + kInsert + Line2("load", 0, "verify_log", "\"x\": 1"), "trace line 3: verify_log: unknown argument"},
      {kHeader + kInsert + Line2("load", 0, "release_hold", "\"hold_ref\": 1"),
       "trace line 3: release_hold: hold_ref 1 is not a place_hold line"},
      {kHeader + kInsert + Line2("load", 0, "place_hold", "\"external_id\": \"S000001\", \"scope\": \"RECORD\""),
       "record_ref is required for RECORD scope"},
      {kHeader + kInsert + Line2("load", 0, "request_erasure", "\"external_id\": \"S000001\", \"stop_after\": \"key\""),
       "stop_after must be"},
      {kHeader + kInsert + Line2("load", 0, "history", h + ", \"extra\": 1"),
       "trace line 3: history: unknown argument \"extra\""},
      {kHeader + kInsert + Line2("load", 0, "history", "\"external_id\": \"S000001\""),
       "trace line 3: history: missing argument \"record_ref\""},
      {kHeader + kInsert + Line2("load", 0, "history", "\"external_id\": \"S000001\", \"record_ref\": 2"),
       "trace line 3: history: record_ref 2 must name an earlier line"},
      {kHeader + kInsert + Line2("load", 1, "history", h), "another thread of the same phase"},
      {kHeader + kInsert + Line2("load", 0, "read_valid_at", h + ", \"v\": \"2027-02-30\""),
       "trace line 3: read_valid_at: v: invalid date"},
      {kHeader + kInsert + Line2("load", 0, "read_known_at", h + ", \"k\": 1.5"),
       "trace line 3: read_known_at: k must be an integer"},
      {kHeader + kInsert + Line2("load", 0, "advance_clock", "\"days\": 0"), "trace line 3: advance_clock: days"},
      {kHeader + kInsert + Line2("load", 0, "correct", h + ", \"valid_from\": \"2027-01-05\", \"payload\": 7"),
       "trace line 3: correct: payload must be a JSON object"},
      {kHeader + kInsert + Line2("load", 0, "history", "\"external_id\": \"\", \"record_ref\": 1"),
       "external_id must be a string of 1 to 64 bytes"},
      {kHeader + kInsert +
           "{\"seq\": 2, \"phase\": \"load\", \"thread\": 0, \"op\": \"history\", \"args\": {" + h + "}, \"x\": 1}\n",
       "trace line 3: unknown field \"x\""},
      {kHeader + kInsert + Line2("measure", 0, "history", h) +
           "{\"seq\": 3, \"phase\": \"load\", \"thread\": 0, \"op\": \"history\", \"args\": {" + h + "}}\n",
       "trace line 4: phase load after measure"},
  };
  for (const Case& c : cases) {
    auto t = ParseText(c.text);
    ASSERT_FALSE(t.ok()) << "accepted:\n" << c.text;
    EXPECT_NE(t.status().message().find(c.expect), std::string::npos)
        << "got: " << t.status().message() << "\nwant: " << c.expect;
  }
  // A ref to a line of another thread IS allowed from a later phase.
  EXPECT_TRUE(ParseText(kHeader + kInsert + Line2("measure", 3, "history", h)).ok());
}

// T15 with erasure (ADR-9 item 2: "request states join T15 when erasure exists"): a trace
// with retention changes, holds, requests (some with stop_after=block), cancels, resumes,
// erasure_status and status_by_token, replayed twice in deterministic mode.
TEST(T15, ErasureTraceReplaysIdenticallyWithRequestStates) {
  testing::TraceGenOptions o;
  o.erasure = true;
  auto trace = ParseText(testing::GenerateTrace(21, o));
  ASSERT_TRUE(trace.ok()) << trace.status().ToString();
  ReplayOptions det;
  det.deterministic = true;
  ReplayRun a = Replay(trace.value(), det, "t15e");
  ReplayRun b = Replay(trace.value(), det, "t15f");
  ASSERT_TRUE(a.error.empty()) << a.error;
  ASSERT_TRUE(b.error.empty()) << b.error;
  std::map<std::string, int> by;
  for (std::size_t i = 0; i < a.records.size(); ++i) {
    ASSERT_EQ(a.records[i].output, b.records[i].output) << "seq " << a.records[i].seq;
    ++by[std::string(bench::TraceOpName(a.records[i].kind)) + " " + CodeName(a.records[i].status)];
    EXPECT_NE(a.records[i].status, Code::kError) << a.records[i].output;
  }
  EXPECT_EQ(a.state, b.state);
  int states = 0;
  for (const char* st : {"POSTPONED", "COMPLETED", "ACCESS_BLOCKED", "CANCELLED"}) {
    if (a.state.find(st) != std::string::npos) ++states;
  }
  EXPECT_GE(states, 3) << "the trace reaches several request states:\n" << a.state.substr(a.state.size() > 3000 ? a.state.size() - 3000 : 0);
  EXPECT_GT(by["request_erasure OK"], 0);
  EXPECT_GT(by["erasure_status OK"], 0);
  EXPECT_GT(by["status_by_token OK"], 0);
  EXPECT_GT(by["verify_log OK"], 0);
  for (const OpRecord& x : a.records) {
    if (x.kind == TraceOpKind::kVerifyLog) { EXPECT_NE(x.output.find("; OK events="), std::string::npos) << x.output; }
  }
  std::printf("T15 erasure trace: %zu lines;", a.records.size());
  for (const auto& [k, n] : by) std::printf(" %s=%d", k.c_str(), n);
  std::printf("\n");
}

}  // namespace
}  // namespace forgetlsm
