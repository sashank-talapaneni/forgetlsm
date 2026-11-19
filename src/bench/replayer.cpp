#include "bench/replayer.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <istream>
#include <map>
#include <random>
#include <set>
#include <thread>

#include "engine/bitemporal.h"
#include "engine/json.h"

namespace forgetlsm::bench {

const char* PhaseName(Phase p) {
  switch (p) {
    case Phase::kLoad: return "load";
    case Phase::kWarmup: return "warmup";
    case Phase::kMeasure: return "measure";
  }
  return "?";
}

const char* TraceOpName(TraceOpKind k) {
  switch (k) {
    case TraceOpKind::kInsertRecord: return "insert_record";
    case TraceOpKind::kCorrect: return "correct";
    case TraceOpKind::kReadCurrent: return "read_current";
    case TraceOpKind::kReadValidAt: return "read_valid_at";
    case TraceOpKind::kReadKnownAt: return "read_known_at";
    case TraceOpKind::kReadBitemporal: return "read_bitemporal";
    case TraceOpKind::kHistory: return "history";
    case TraceOpKind::kAdvanceClock: return "advance_clock";
    case TraceOpKind::kSetRetention: return "set_retention";
    case TraceOpKind::kPlaceHold: return "place_hold";
    case TraceOpKind::kReleaseHold: return "release_hold";
    case TraceOpKind::kRequestErasure: return "request_erasure";
    case TraceOpKind::kResumeErasure: return "resume_erasure";
    case TraceOpKind::kCancelErasure: return "cancel_erasure";
    case TraceOpKind::kErasureStatus: return "erasure_status";
    case TraceOpKind::kStatusByToken: return "status_by_token";
    case TraceOpKind::kVerifyLog: return "verify_log";
    case TraceOpKind::kInspectFiles: return "inspect_files";
  }
  return "?";
}

std::string BuildPayload(std::uint64_t seed, std::uint64_t seq, const std::string& canonical_json,
                         std::size_t payload_size, bool canary) {
  static const char kHex[] = "0123456789abcdef";
  std::mt19937_64 rng(seed ^ (seq * 0x9E3779B97F4A7C15ULL));
  auto hex = [&] { return kHex[rng() & 0xF]; };  // one PRNG draw per hex character
  std::string out;
  out.reserve(std::max(payload_size, canonical_json.size() + 32));
  if (canary) {
    out += "FLCANARY";
    for (int i = 0; i < 24; ++i) out += hex();
  }
  out += canonical_json;
  while (out.size() < payload_size) out += hex();
  return out;
}

std::string BuildPayloadWithCanary(std::uint64_t seed, std::uint64_t seq, const std::string& canonical_json,
                                   std::size_t payload_size, const std::string& canary) {
  static const char kHex[] = "0123456789abcdef";
  std::mt19937_64 rng(seed ^ (seq * 0x9E3779B97F4A7C15ULL));
  std::string out = canary + canonical_json;
  while (out.size() < payload_size) out += kHex[rng() & 0xF];
  return out;
}

namespace {

constexpr std::size_t kMaxPayloadSize = 1 << 20;
constexpr int kMaxThreads = 1024;

struct ArgSpec {
  std::set<std::string> required;
  std::set<std::string> optional;
};

const std::map<std::string, TraceOpKind>& Implemented() {
  static const std::map<std::string, TraceOpKind> m = {
      {"insert_record", TraceOpKind::kInsertRecord}, {"correct", TraceOpKind::kCorrect},
      {"read_current", TraceOpKind::kReadCurrent},   {"read_valid_at", TraceOpKind::kReadValidAt},
      {"read_known_at", TraceOpKind::kReadKnownAt},  {"read_bitemporal", TraceOpKind::kReadBitemporal},
      {"history", TraceOpKind::kHistory},            {"advance_clock", TraceOpKind::kAdvanceClock},
      {"set_retention", TraceOpKind::kSetRetention}, {"place_hold", TraceOpKind::kPlaceHold},
      {"release_hold", TraceOpKind::kReleaseHold},   {"request_erasure", TraceOpKind::kRequestErasure},
      {"resume_erasure", TraceOpKind::kResumeErasure}, {"cancel_erasure", TraceOpKind::kCancelErasure},
      {"erasure_status", TraceOpKind::kErasureStatus}, {"status_by_token", TraceOpKind::kStatusByToken},
      {"verify_log", TraceOpKind::kVerifyLog},       {"inspect_files", TraceOpKind::kInspectFiles}};
  return m;
}

// Operations of docs/trace-schema.md that later phases implement.
const std::set<std::string>& Later() {
  static const std::set<std::string> s = {};
  return s;
}

const ArgSpec& Spec(TraceOpKind k) {
  static const std::map<TraceOpKind, ArgSpec> m = {
      {TraceOpKind::kInsertRecord,
       {{"external_id", "valid_from", "retention_until", "policy_class", "payload"}, {"payload_size", "canary"}}},
      {TraceOpKind::kCorrect, {{"external_id", "record_ref", "valid_from", "payload"}, {"valid_to", "payload_size"}}},
      {TraceOpKind::kReadCurrent, {{"external_id", "record_ref"}, {}}},
      {TraceOpKind::kReadValidAt, {{"external_id", "record_ref", "v"}, {}}},
      {TraceOpKind::kReadKnownAt, {{"external_id", "record_ref", "k"}, {}}},
      {TraceOpKind::kReadBitemporal, {{"external_id", "record_ref", "v", "k"}, {}}},
      {TraceOpKind::kHistory, {{"external_id", "record_ref"}, {}}},
      {TraceOpKind::kAdvanceClock, {{"days"}, {}}},
      {TraceOpKind::kSetRetention, {{"external_id", "record_ref", "retention_until"}, {}}},
      {TraceOpKind::kPlaceHold, {{"external_id", "scope"}, {"record_ref"}}},
      {TraceOpKind::kReleaseHold, {{"hold_ref"}, {}}},
      {TraceOpKind::kRequestErasure, {{"external_id"}, {"stop_after"}}},
      {TraceOpKind::kResumeErasure, {{"request_ref"}, {}}},
      {TraceOpKind::kCancelErasure, {{"request_ref"}, {}}},
      {TraceOpKind::kErasureStatus, {{"request_ref"}, {}}},
      {TraceOpKind::kStatusByToken, {{"subject_ref"}, {}}},
      {TraceOpKind::kVerifyLog, {{}, {}}},
      {TraceOpKind::kInspectFiles, {{"subject_ref"}, {}}},
  };
  return m.at(k);
}

Result<std::uint64_t> AsUint64(const json::Value& v, const std::string& name) {
  if (!v.is_number()) return Status::Error(name + " must be a non-negative integer");
  const std::string& s = v.number_lexeme();
  if (s.empty() || s[0] == '-' || s.find_first_of(".eE") != std::string::npos) {
    return Status::Error(name + " must be a non-negative integer, got " + s);
  }
  errno = 0;
  char* end = nullptr;
  unsigned long long x = std::strtoull(s.c_str(), &end, 10);
  if (errno == ERANGE || *end != '\0') return Status::Error(name + " out of range: " + s);
  return static_cast<std::uint64_t>(x);
}

Result<std::int64_t> AsInt(const json::Value& v, const std::string& name, std::int64_t lo, std::int64_t hi) {
  auto x = v.as_int64();
  if (!x.ok()) return Status::Error(name + " must be an integer");
  if (x.value() < lo || x.value() > hi) {
    return Status::Error(name + " must be in [" + std::to_string(lo) + ", " + std::to_string(hi) + "]");
  }
  return x.value();
}

Result<Day> AsDay(const json::Value& v, const std::string& name) {
  if (!v.is_string()) return Status::Error(name + " must be a \"YYYY-MM-DD\" string");
  auto d = ParseDay(v.as_string());
  if (!d.ok()) return Status::Error(name + ": " + d.status().message());
  return d.value();
}

struct LineInfo {
  TraceOpKind kind;
  Phase phase;
  int thread;
};

class TraceParser {
 public:
  Result<Trace> Parse(std::istream& in) {
    std::string line;
    std::size_t n = 0;
    while (std::getline(in, line)) {
      ++n;
      Status st = n == 1 ? Header(line) : OpLine(line, n);
      if (!st.ok()) return Status::Error("trace line " + std::to_string(n) + ": " + st.message());
    }
    if (n == 0) return Status::Error("trace line 1: empty trace (header missing)");
    return std::move(trace_);
  }

 private:
  Status Header(const std::string& line) {
    auto v = json::Parse(line);
    if (!v.ok()) return v.status();
    const json::Value* h = v.value().find("trace_header");
    if (h == nullptr || !h->is_object() || v.value().as_object().size() != 1) {
      return Status::Error("the first line must be {\"trace_header\": {...}}");
    }
    const json::Value* version = h->find("version");
    if (version == nullptr) return Status::Error("trace_header.version missing");
    auto ver = AsInt(*version, "trace_header.version", 1, 1);
    if (!ver.ok()) return ver.status();
    const json::Value* seed = h->find("seed");
    if (seed == nullptr) return Status::Error("trace_header.seed missing");
    auto s = AsUint64(*seed, "trace_header.seed");
    if (!s.ok()) return s.status();
    trace_.seed = s.value();
    if (const json::Value* sd = h->find("start_day")) {
      if (!sd->is_string()) return Status::Error("trace_header.start_day must be a date string");
      auto d = ParseDay(sd->as_string());
      if (!d.ok()) return Status::Error("trace_header.start_day: " + d.status().message());
      trace_.start_day = d.value();
    }
    return Status::Ok();
  }

  Status OpLine(const std::string& line, std::size_t n) {
    if (line.empty()) return Status::Error("blank line");
    auto parsed = json::Parse(line);
    if (!parsed.ok()) return parsed.status();
    const json::Value& v = parsed.value();
    if (!v.is_object()) return Status::Error("an operation line must be a JSON object");
    for (const auto& [key, _] : v.as_object()) {
      if (key != "seq" && key != "phase" && key != "thread" && key != "op" && key != "args") {
        return Status::Error("unknown field \"" + key + "\"");
      }
    }
    for (const char* f : {"seq", "phase", "thread", "op", "args"}) {
      if (v.find(f) == nullptr) return Status::Error(std::string("missing field \"") + f + "\"");
    }
    TraceOp op;
    auto seq = AsUint64(*v.find("seq"), "seq");
    if (!seq.ok()) return seq.status();
    if (seq.value() != n - 1) {
      return Status::Error("seq " + std::to_string(seq.value()) + ", expected " + std::to_string(n - 1));
    }
    op.seq = seq.value();
    const json::Value& phase = *v.find("phase");
    if (!phase.is_string()) return Status::Error("phase must be a string");
    if (phase.as_string() == "load") op.phase = Phase::kLoad;
    else if (phase.as_string() == "warmup") op.phase = Phase::kWarmup;
    else if (phase.as_string() == "measure") op.phase = Phase::kMeasure;
    else return Status::Error("phase must be load, warmup or measure, got \"" + phase.as_string() + "\"");
    if (!trace_.ops.empty() && op.phase < trace_.ops.back().phase) {
      return Status::Error(std::string("phase ") + PhaseName(op.phase) + " after " +
                           PhaseName(trace_.ops.back().phase) + " (phases run load, warmup, measure)");
    }
    auto thread = AsInt(*v.find("thread"), "thread", 0, kMaxThreads - 1);
    if (!thread.ok()) return thread.status();
    op.thread = static_cast<int>(thread.value());
    const json::Value& name = *v.find("op");
    if (!name.is_string()) return Status::Error("op must be a string");
    auto it = Implemented().find(name.as_string());
    if (it == Implemented().end()) {
      if (Later().count(name.as_string()) != 0) {
        return Status::Error("op " + name.as_string() + " is not implemented yet (later phase)");
      }
      return Status::Error("unknown op \"" + name.as_string() + "\"");
    }
    op.kind = it->second;
    const json::Value& args = *v.find("args");
    if (!args.is_object()) return Status::Error("args must be an object");
    Status st = Args(args, op);
    if (!st.ok()) return Status::Error(std::string(TraceOpName(op.kind)) + ": " + st.message());
    lines_.push_back({op.kind, op.phase, op.thread});
    trace_.threads = std::max(trace_.threads, op.thread + 1);
    trace_.ops.push_back(std::move(op));
    return Status::Ok();
  }

  Status Args(const json::Value& args, TraceOp& op) {
    const ArgSpec& spec = Spec(op.kind);
    for (const auto& [key, _] : args.as_object()) {
      if (spec.required.count(key) == 0 && spec.optional.count(key) == 0) {
        return Status::Error("unknown argument \"" + key + "\"");
      }
    }
    for (const std::string& key : spec.required) {
      if (args.find(key) == nullptr) return Status::Error("missing argument \"" + key + "\"");
    }
    if (const json::Value* x = args.find("external_id")) {
      if (!x->is_string() || x->as_string().empty() || x->as_string().size() > 64) {
        return Status::Error("external_id must be a string of 1 to 64 bytes");
      }
      op.external_id = x->as_string();
    }
    if (const json::Value* x = args.find("record_ref")) {
      auto ref = AsUint64(*x, "record_ref");
      if (!ref.ok()) return ref.status();
      if (ref.value() < 1 || ref.value() >= op.seq) {
        return Status::Error("record_ref " + std::to_string(ref.value()) + " must name an earlier line");
      }
      const LineInfo& target = lines_[ref.value() - 1];
      if (target.kind != TraceOpKind::kInsertRecord) {
        return Status::Error("record_ref " + std::to_string(ref.value()) + " is not an insert_record line");
      }
      if (target.thread != op.thread && !(target.phase < op.phase)) {
        return Status::Error("record_ref " + std::to_string(ref.value()) +
                             " is in another thread of the same phase (ADR-3: same thread or an earlier phase)");
      }
      op.record_ref = ref.value();
    }
    // hold_ref, request_ref, subject_ref: an earlier line of the right op, same thread or an
    // earlier phase (ADR-3 item 2).
    struct RefSpec {
      const char* name;
      TraceOpKind target;
      std::uint64_t* out;
    };
    for (const RefSpec& r : {RefSpec{"hold_ref", TraceOpKind::kPlaceHold, &op.hold_ref},
                             RefSpec{"request_ref", TraceOpKind::kRequestErasure, &op.request_ref},
                             RefSpec{"subject_ref", TraceOpKind::kInsertRecord, &op.subject_ref}}) {
      const json::Value* x = args.find(r.name);
      if (x == nullptr) continue;
      auto ref = AsUint64(*x, r.name);
      if (!ref.ok()) return ref.status();
      const std::string name = r.name;
      if (ref.value() < 1 || ref.value() >= op.seq) {
        return Status::Error(name + " " + std::to_string(ref.value()) + " must name an earlier line");
      }
      const LineInfo& target = lines_[ref.value() - 1];
      if (target.kind != r.target) {
        return Status::Error(name + " " + std::to_string(ref.value()) + " is not a " + TraceOpName(r.target) + " line");
      }
      if (target.thread != op.thread && !(target.phase < op.phase)) {
        return Status::Error(name + " " + std::to_string(ref.value()) +
                             " is in another thread of the same phase (ADR-3: same thread or an earlier phase)");
      }
      *r.out = ref.value();
    }
    if (const json::Value* x = args.find("scope")) {
      if (!x->is_string() || (x->as_string() != "SUBJECT" && x->as_string() != "RECORD")) {
        return Status::Error("scope must be \"SUBJECT\" or \"RECORD\"");
      }
      op.scope = x->as_string() == "SUBJECT" ? values::HoldScope::kSubject : values::HoldScope::kRecord;
      if ((op.scope == values::HoldScope::kRecord) != (args.find("record_ref") != nullptr)) {
        return Status::Error("record_ref is required for RECORD scope and not allowed for SUBJECT");
      }
    }
    if (const json::Value* x = args.find("stop_after")) {
      if (!x->is_string() || x->as_string() != "block") return Status::Error("stop_after must be \"block\"");
      op.stop_after_block = true;
    }
    for (const char* key : {"valid_from", "retention_until", "v"}) {
      if (const json::Value* x = args.find(key)) {
        auto d = AsDay(*x, key);
        if (!d.ok()) return d.status();
        if (std::string(key) == "valid_from") op.valid_from = d.value();
        if (std::string(key) == "retention_until") op.retention_until = d.value();
        if (std::string(key) == "v") op.v = d.value();
      }
    }
    if (const json::Value* x = args.find("valid_to")) {
      if (!x->is_null()) {
        auto d = AsDay(*x, "valid_to");
        if (!d.ok()) return d.status();
        op.valid_to = d.value();
      }
    }
    if (const json::Value* x = args.find("k")) {
      auto k = AsInt(*x, "k", INT64_MIN, INT64_MAX);
      if (!k.ok()) return k.status();
      op.k = k.value();
    }
    if (const json::Value* x = args.find("policy_class")) {
      auto p = AsInt(*x, "policy_class", 0, 1);
      if (!p.ok()) return p.status();
      op.policy_class = static_cast<std::uint8_t>(p.value());
    }
    if (const json::Value* x = args.find("days")) {
      auto d = AsInt(*x, "days", 1, 36500);
      if (!d.ok()) return d.status();
      op.days = static_cast<std::int32_t>(d.value());
    }
    if (const json::Value* x = args.find("payload")) {
      if (!x->is_object()) return Status::Error("payload must be a JSON object");
      std::size_t size = 256;
      if (const json::Value* ps = args.find("payload_size")) {
        auto p = AsInt(*ps, "payload_size", 1, kMaxPayloadSize);
        if (!p.ok()) return p.status();
        size = static_cast<std::size_t>(p.value());
      }
      bool canary = false;
      if (const json::Value* c = args.find("canary")) {
        if (!c->is_bool()) return Status::Error("canary must be true or false");
        canary = c->as_bool();
      }
      if (op.kind == TraceOpKind::kCorrect && !trace_.ops[op.record_ref - 1].canary.empty()) {
        // Every version of a canary record carries the canary (spec section 11).
        op.canary = trace_.ops[op.record_ref - 1].canary;
        op.payload = BuildPayloadWithCanary(trace_.seed, op.seq, json::Canonical(*x), size, op.canary);
      } else {
        op.payload = BuildPayload(trace_.seed, op.seq, json::Canonical(*x), size, canary);
        if (canary) op.canary = op.payload.substr(0, 32);
      }
    }
    return Status::Ok();
  }

  Trace trace_;
  std::vector<LineInfo> lines_;  // by seq - 1
};

std::string VersionsText(const std::vector<Version>& vs) {
  std::string out;
  for (const Version& v : vs) out += "; " + FormatVersion(v);
  return out;
}

}  // namespace

Result<Trace> ParseTrace(std::istream& in) { return TraceParser().Parse(in); }

Result<Trace> ParseTraceFile(const std::string& path) {
  std::ifstream in(path);
  if (!in) return Status::Error("cannot open trace " + path);
  return ParseTrace(in);
}

Result<std::vector<OpRecord>> Replayer::Run(const Trace& trace, const ReplayOptions& options) {
  using Clock = std::chrono::steady_clock;
  std::vector<OpRecord> records(trace.ops.size());
  // record_ref -> record_id, by seq. A slot is written by the thread replaying that
  // insert and read only later in the same thread or in a later phase (after the phase
  // barrier), so it needs no lock.
  std::vector<std::uint64_t> record_ids(trace.ops.size() + 1, 0);
  // Same rule for holds, requests and the tokens of subject-creating inserts.
  std::vector<std::int64_t> hold_ids(trace.ops.size() + 1, 0), request_ids(trace.ops.size() + 1, 0);
  std::vector<keys::Token> tokens(trace.ops.size() + 1);
  std::vector<bool> token_known(trace.ops.size() + 1, false), wants_token(trace.ops.size() + 1, false);
  for (const TraceOp& op : trace.ops) {
    if (op.subject_ref != 0) wants_token[op.subject_ref] = true;
  }
  const auto t0 = Clock::now();
  origin_us_ = std::chrono::duration_cast<std::chrono::microseconds>(t0.time_since_epoch()).count();
  request_ids_.clear();

  auto run_one = [&](const TraceOp& op) {
    OpRecord& r = records[op.seq - 1];
    r.seq = op.seq;
    r.thread = op.thread;
    r.kind = op.kind;
    r.phase = op.phase;
    const std::uint64_t rid = op.record_ref == 0 ? 0 : record_ids[op.record_ref];
    const auto start = Clock::now();
    Status st;
    std::string out;
    switch (op.kind) {
      case TraceOpKind::kInsertRecord: {
        auto x = store_.insert_record(op.external_id, op.valid_from, op.payload, op.retention_until,
                                      op.policy_class);
        st = x.status();
        if (x.ok()) {
          record_ids[op.seq] = x.value();
          out = " " + std::to_string(x.value());
          if (wants_token[op.seq]) {
            auto t = store_.TokenOf(op.external_id);
            if (t.ok()) {
              tokens[op.seq] = t.value();
              token_known[op.seq] = true;
            }
          }
        }
        break;
      }
      case TraceOpKind::kCorrect: {
        auto x = store_.correct(op.external_id, rid, op.valid_from, op.valid_to, op.payload);
        st = x.status();
        if (x.ok()) {
          for (std::uint64_t id : x.value()) out += " " + std::to_string(id);
        }
        break;
      }
      case TraceOpKind::kReadCurrent:
      case TraceOpKind::kReadValidAt: {
        auto x = op.kind == TraceOpKind::kReadCurrent ? store_.read_current(op.external_id, rid)
                                                      : store_.read_valid_at(op.external_id, rid, op.v);
        st = x.status();
        if (x.ok()) out = "; " + FormatVersion(x.value());
        break;
      }
      case TraceOpKind::kReadKnownAt:
      case TraceOpKind::kReadBitemporal:
      case TraceOpKind::kHistory: {
        auto x = op.kind == TraceOpKind::kReadKnownAt ? store_.read_known_at(op.external_id, rid, op.k)
                 : op.kind == TraceOpKind::kReadBitemporal
                     ? store_.read_bitemporal(op.external_id, rid, op.v, op.k)
                     : store_.history(op.external_id, rid);
        st = x.status();
        if (x.ok()) out = VersionsText(x.value());
        break;
      }
      case TraceOpKind::kAdvanceClock: {
        auto x = store_.advance_clock(clock_, op.days);  // moves the clock and rechecks
        st = x.status();
        if (x.ok()) out = " day " + FormatDay(x.value());
        break;
      }
      case TraceOpKind::kSetRetention:
        st = store_.set_retention(op.external_id, rid, op.retention_until);
        break;
      case TraceOpKind::kPlaceHold: {
        auto x = store_.place_hold(op.external_id, op.scope, op.scope == values::HoldScope::kRecord ? rid : 0);
        st = x.status();
        if (x.ok()) {
          hold_ids[op.seq] = x.value();
          out = " " + std::to_string(x.value());
        }
        break;
      }
      case TraceOpKind::kReleaseHold:
        st = hold_ids[op.hold_ref] == 0 ? Status::NotFound("hold_ref names a failed place_hold")
                                         : store_.release_hold(hold_ids[op.hold_ref]);
        break;
      case TraceOpKind::kRequestErasure: {
        auto x = store_.request_erasure(op.external_id, op.stop_after_block ? StopAfter::kBlock : StopAfter::kNone);
        st = x.status();
        if (x.ok()) {
          request_ids[op.seq] = x.value();
          out = " " + std::to_string(x.value());
        }
        break;
      }
      case TraceOpKind::kResumeErasure:
      case TraceOpKind::kCancelErasure:
      case TraceOpKind::kErasureStatus: {
        const std::int64_t id = request_ids[op.request_ref];
        if (id == 0) {
          st = Status::NotFound("request_ref names a failed request_erasure");
        } else if (op.kind == TraceOpKind::kResumeErasure) {
          st = store_.resume_erasure(id);
        } else if (op.kind == TraceOpKind::kCancelErasure) {
          st = store_.cancel_erasure(id);
        } else {
          auto x = store_.erasure_status(id);
          st = x.status();
          if (x.ok()) out = "; " + x.value().ToString();
        }
        break;
      }
      case TraceOpKind::kInspectFiles:
        if (!token_known[op.subject_ref]) {
          st = Status::NotFound("subject_ref names an insert that did not create a subject");
        } else {
          out = "; " + store_.inspect_files(tokens[op.subject_ref]).ToString();
        }
        break;
      case TraceOpKind::kVerifyLog: {
        auto x = store_.verify_log();
        st = x.status();
        if (x.ok()) out = "; " + x.value().ToString();
        break;
      }
      case TraceOpKind::kStatusByToken: {
        if (!token_known[op.subject_ref]) {
          st = Status::NotFound("subject_ref names an insert that did not create a subject");
        } else {
          auto x = store_.status_by_token(tokens[op.subject_ref]);
          st = x.status();
          if (x.ok()) out = "; " + x.value().ToString();
        }
        break;
      }
    }
    const auto end = Clock::now();
    r.start_us = std::chrono::duration_cast<std::chrono::microseconds>(start - t0).count();
    r.latency_us = std::chrono::duration_cast<std::chrono::microseconds>(end - start).count();
    r.status = st.code();
    r.output = st.ToString() + out;
    // Deterministic mode: request states are deterministic too (outside the timed span).
    if (options.deterministic) store_.WaitForErasureIdle();
  };

  for (Phase phase : {Phase::kLoad, Phase::kWarmup, Phase::kMeasure}) {
    // This phase's lines per trace thread, in seq order.
    std::vector<std::vector<const TraceOp*>> by_thread(static_cast<std::size_t>(std::max(trace.threads, 1)));
    std::vector<const TraceOp*> all;
    for (const TraceOp& op : trace.ops) {
      if (op.phase != phase) continue;
      by_thread[static_cast<std::size_t>(op.thread)].push_back(&op);
      all.push_back(&op);
    }
    if (all.empty()) continue;
    if (options.deterministic) {
      for (const TraceOp* op : all) run_one(*op);
      if (options.after_phase) options.after_phase(phase);
      continue;
    }
    unsigned workers = static_cast<unsigned>(by_thread.size());
    if (options.max_threads > 0) workers = std::min(workers, options.max_threads);
    std::vector<std::thread> pool;
    for (unsigned w = 0; w < workers; ++w) {
      pool.emplace_back([&, w] {
        for (std::size_t t = w; t < by_thread.size(); t += workers) {
          for (const TraceOp* op : by_thread[t]) run_one(*op);
        }
      });
    }
    for (auto& th : pool) th.join();  // phase barrier
    if (options.after_phase) options.after_phase(phase);
  }
  for (const TraceOp& op : trace.ops) {
    if (op.kind == TraceOpKind::kRequestErasure) request_ids_[op.seq] = request_ids[op.seq];
  }
  return records;
}

Status WriteLatencyCsv(const std::string& path, const std::vector<OpRecord>& records) {
  std::ofstream out(path);
  if (!out) return Status::Error("cannot write " + path);
  out << "seq,thread,op,start_us,latency_us,status\n";
  for (const OpRecord& r : records) {
    out << r.seq << ',' << r.thread << ',' << TraceOpName(r.kind) << ',' << r.start_us << ','
        << r.latency_us << ',' << CodeName(r.status) << '\n';
  }
  out.close();
  return out ? Status::Ok() : Status::Error("write failed: " + path);
}

}  // namespace forgetlsm::bench
