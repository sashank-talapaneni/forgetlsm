// The executor shared by the CLI and serve (ADR-19). See commands.h.
#include "cli/commands.h"

#include <unistd.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "engine/audit.h"
#include "engine/filecheck.h"

namespace forgetlsm::cli {
namespace {

using json::Value;
using values::RequestState;

const char* const kOps[] = {"insert_record",   "correct",         "read_current",   "read_valid_at",
                            "read_known_at",   "read_bitemporal", "history",        "set_retention",
                            "place_hold",      "release_hold",    "request_erasure", "resume_erasure",
                            "erasure_status",  "cancel_erasure",  "status_by_token", "verify_log",
                            "inspect_files",   "advance_clock",   "clock_now",      "describe_subject",
                            "list_requests",   "audit_events",    "statistics",     "cleanup_pause",
                            nullptr};

Value Str(const std::string& s) { return Value::String(s); }
Value Int(std::int64_t v) { return Value::Number(std::to_string(v)); }
Value UInt(std::uint64_t v) { return Value::Number(std::to_string(v)); }
// 64-bit engine ids exceed 2^53, so JSON carries them as decimal strings (ADR-19).
Value Id(std::uint64_t v) { return Value::String(std::to_string(v)); }
Value Id(std::int64_t v) { return Value::String(std::to_string(v)); }
Value DayValue(Day d) { return d == kOpenValidEnd ? Value::Null() : Str(FormatDay(d)); }
Value TxValue(TxTime t) { return t == kOpenTxEnd || t == kNoTxTime ? Value::Null() : Int(t); }
std::string DayText(Day d) { return d == kOpenValidEnd ? "open" : FormatDay(d); }
std::string TxText(TxTime t) { return t == kOpenTxEnd ? "open" : t == kNoTxTime ? "-" : FormatTx(t); }

// A thrown usage problem (bad or missing argument): becomes a usage-error Response.
struct Usage {
  std::string message;
};

class Args {
 public:
  explicit Args(const Value::Object& a) : a_(a) {}
  const Value* find(const char* k) const {
    auto it = a_.find(k);
    return it == a_.end() || it->second.is_null() ? nullptr : &it->second;
  }
  std::string str(const char* k) const {
    const Value* v = find(k);
    if (!v) throw Usage{std::string("missing argument ") + k};
    if (v->is_string()) return v->as_string();
    if (v->kind() == Value::Kind::kNumber) return v->number_lexeme();
    throw Usage{std::string(k) + " must be a string"};
  }
  std::int64_t integer(const char* k, std::int64_t lo, std::int64_t hi) const {
    const std::string s = str(k);
    std::size_t used = 0;
    long long v = 0;
    try {
      v = std::stoll(s, &used);
    } catch (const std::exception&) {
      used = 0;
    }
    if (used != s.size() || s.empty()) throw Usage{std::string(k) + " must be an integer, got \"" + s + "\""};
    if (v < lo || v > hi) {
      throw Usage{std::string(k) + " must be between " + std::to_string(lo) + " and " + std::to_string(hi)};
    }
    return v;
  }
  std::uint64_t id(const char* k) const { return static_cast<std::uint64_t>(integer(k, 1, INT64_MAX)); }
  Day day(const char* k) const {
    const std::string s = str(k);
    auto d = ParseDay(s);
    if (!d.ok()) throw Usage{std::string(k) + " must be a date YYYY-MM-DD, got \"" + s + "\""};
    return d.value();
  }
  std::optional<Day> opt_day(const char* k) const {
    if (!find(k)) return std::nullopt;
    return day(k);
  }
  // k: microseconds since the epoch, or a date (its midnight UTC, D12).
  TxTime tx(const char* k) const {
    const std::string s = str(k);
    if (s.find('-') != std::string::npos) return static_cast<TxTime>(day(k)) * kMicrosPerDay;
    return integer(k, 0, INT64_MAX);
  }
  bool flag(const char* k, bool def) const {
    const Value* v = find(k);
    if (!v) return def;
    if (v->is_bool()) return v->as_bool();
    if (v->is_string() && (v->as_string() == "true" || v->as_string() == "on")) return true;
    if (v->is_string() && (v->as_string() == "false" || v->as_string() == "off")) return false;
    throw Usage{std::string(k) + " must be true or false"};
  }

 private:
  const Value::Object& a_;
};

keys::Token ParseToken(const std::string& hex) {
  if (hex.size() != 32) throw Usage{"token must be 32 hex characters, got " + std::to_string(hex.size())};
  keys::Token t{};
  for (std::size_t i = 0; i < 16; ++i) {
    auto nib = [&](char c) -> int {
      if (c >= '0' && c <= '9') return c - '0';
      if (c >= 'a' && c <= 'f') return c - 'a' + 10;
      if (c >= 'A' && c <= 'F') return c - 'A' + 10;
      throw Usage{"token must be hex, got \"" + hex + "\""};
    };
    t[i] = static_cast<std::uint8_t>(nib(hex[2 * i]) << 4 | nib(hex[2 * i + 1]));
  }
  return t;
}

Value VersionJson(const Version& v) {
  return Value::MakeObject({{"record_id", Id(v.record_id)},
                            {"version_id", Id(v.version_id)},
                            {"valid_start", DayValue(v.valid_start)},
                            {"valid_end", DayValue(v.valid_end)},
                            {"tx_start", TxValue(v.tx_start)},
                            {"tx_end", TxValue(v.tx_end)},
                            {"payload", Str(v.payload)}});
}
std::string VersionText(const Version& v) {
  return "version " + std::to_string(v.version_id) + "  valid [" + DayText(v.valid_start) + ", " +
         DayText(v.valid_end) + ")  tx [" + TxText(v.tx_start) + ", " + TxText(v.tx_end) + ")  payload " + v.payload;
}

Value BlockerJson(const values::RequestBlocker& b) {
  if (b.kind == 0) {
    return Value::MakeObject({{"reason", Str("RETENTION_ACTIVE")},
                              {"record_id", Id(b.record_id)},
                              {"retention_until", DayValue(b.retention_until)}});
  }
  const auto scope = static_cast<values::HoldScope>(b.scope);
  return Value::MakeObject({{"reason", Str("HOLD_ACTIVE")},
                            {"hold_id", Id(b.hold_id)},
                            {"scope", Str(values::HoldScopeName(scope))},
                            {"record_id", scope == values::HoldScope::kRecord ? Id(b.record_id) : Value::Null()}});
}
std::string BlockerText(const values::RequestBlocker& b) {
  if (b.kind == 0) {
    return "RETENTION_ACTIVE on record " + std::to_string(b.record_id) + " (retention_until " +
           FormatDay(b.retention_until) + ")";
  }
  const auto scope = static_cast<values::HoldScope>(b.scope);
  return std::string("HOLD_ACTIVE ") + values::HoldScopeName(scope) + " hold " + std::to_string(b.hold_id) +
         (scope == values::HoldScope::kRecord ? " on record " + std::to_string(b.record_id) : "");
}

Value StatusJson(const Context& ctx, const ErasureStatus& s, std::string* text) {
  const auto& q = s.q;
  Value::Array blockers;
  for (const auto& b : q.blockers) blockers.push_back(BlockerJson(b));
  Value::Object o{{"request_id", Id(s.request_id)},
                  {"token", Str(keys::TokenHex(q.token))},
                  {"state", Str(values::RequestStateName(q.state))},
                  {"paused", Value::Bool(s.paused())},
                  {"stop_after_block", Value::Bool(q.stop_after_block)},
                  {"needs_attention", Value::Bool(q.needs_attention)},
                  {"attempt", UInt(q.attempt)},
                  {"recheck_day", DayValue(q.recheck_day)},
                  {"blockers", Value::MakeArray(std::move(blockers))},
                  {"key_removal_skipped", Value::Bool(!ctx.encrypt && q.key_removed_at != kNoTxTime)},
                  {"deadline_real_us", q.deadline == 0 ? Value::Null() : Int(q.deadline)},
                  {"last_error", Str(q.last_error ? "IO_ERROR" : "")}};
  const std::pair<const char*, TxTime> stamps[] = {
      {"requested_at", q.requested_at}, {"postponed_at", q.postponed_at},   {"authorized_at", q.authorized_at},
      {"blocked_at", q.blocked_at},     {"key_removed_at", q.key_removed_at}, {"tombstoned_at", q.tombstoned_at},
      {"completed_at", q.completed_at}, {"cancelled_at", q.cancelled_at}};
  Value::Object st;
  for (const auto& [k, t] : stamps) st[k] = TxValue(t);
  o["timestamps"] = Value::MakeObject(std::move(st));
  // steady_clock milestones of this process (ADR-18 item 2): per-segment latencies.
  const auto m = ctx.store->erasure_milestones(s.request_id);
  auto seg = [&](RequestState a, RequestState b) -> Value {
    if (!m.count(a) || !m.count(b)) return Value::Null();
    return Int(m.at(b) - m.at(a));
  };
  o["latency_us"] = Value::MakeObject({{"authorized_to_blocked", seg(RequestState::kAuthorized, RequestState::kAccessBlocked)},
                                       {"blocked_to_key_removed", seg(RequestState::kAccessBlocked, RequestState::kKeyRemoved)},
                                       {"authorized_to_key_removed", seg(RequestState::kAuthorized, RequestState::kKeyRemoved)},
                                       {"tombstoned_to_clean", seg(RequestState::kCleanupPending, RequestState::kCompleted)},
                                       {"authorized_to_clean", seg(RequestState::kAuthorized, RequestState::kCompleted)}});
  if (text) {
    std::ostringstream t;
    t << "request " << s.request_id << "  state " << values::RequestStateName(q.state);
    if (s.paused()) t << " (paused: stop_after=block, run erase resume)";
    if (q.needs_attention) t << "  NEEDS_ATTENTION";
    t << "\ntoken " << keys::TokenHex(q.token);
    for (const auto& b : q.blockers) t << "\nblocker " << BlockerText(b);
    if (q.recheck_day != kOpenValidEnd) t << "\nrecheck_day " << FormatDay(q.recheck_day);
    for (const auto& [k, tt] : stamps) {
      if (tt == kNoTxTime) continue;
      t << "\n" << k << " " << FormatTx(tt);
      if (std::string(k) == "key_removed_at" && !ctx.encrypt) t << " (KEY_REMOVAL_SKIPPED: encryption off)";
    }
    t << "\nattempt " << q.attempt;
    // Timing lines vary run to run; the demo comparison masks lines starting "timing".
    auto line = [&](const char* label, RequestState a, RequestState b) {
      if (m.count(a) && m.count(b)) t << "\ntiming " << label << " " << (m.at(b) - m.at(a)) << " us";
    };
    line("authorized->access_blocked", RequestState::kAuthorized, RequestState::kAccessBlocked);
    line("access_blocked->key_removed", RequestState::kAccessBlocked, RequestState::kKeyRemoved);
    line("tombstoned->clean (cleanup job)", RequestState::kCleanupPending, RequestState::kCompleted);
    *text = t.str();
  }
  return Value::MakeObject(std::move(o));
}

Value FileCheckJson(const FileCheckResult& r) {
  return Value::MakeObject({{"outcome", Str(FileCheckOutcomeName(r.outcome))},
                            {"passed", Value::Bool(r.passed())},
                            {"files_scanned", UInt(r.files_scanned)},
                            {"entries_scanned", UInt(r.entries_scanned)},
                            {"hits", UInt(r.hits)},
                            {"external_id_checked", Value::Bool(r.external_id_checked)},
                            {"duration_us", Int(r.duration_us)},
                            {"detail", Str(r.detail)}});
}

Response Ok(Value result, std::string text) {
  Response r;
  r.result = std::move(result);
  r.text = std::move(text);
  return r;
}
Response Fail(const Status& s) {
  Response r;
  r.code = s.code();
  r.message = s.message();
  r.text = s.ToString();
  return r;
}

Response Run(Context& ctx, const std::string& op, const Args& a) {
  Store& s = *ctx.store;
  if (op == "insert_record") {
    const std::int64_t pc = a.find("policy_class") ? a.integer("policy_class", 0, 1) : 0;
    // Arguments are checked in a fixed order so the first missing one is named.
    const std::string ext = a.str("external_id");
    const Day from = a.day("valid_from");
    const Day until = a.day("retention_until");
    const std::string payload = a.str("payload");
    auto r = s.insert_record(ext, from, payload, until, static_cast<std::uint8_t>(pc));
    if (!r.ok()) return Fail(r.status());
    return Ok(Value::MakeObject({{"record_id", Id(r.value())}}), "OK record_id " + std::to_string(r.value()));
  }
  if (op == "correct") {
    const std::string ext = a.str("external_id");
    const std::uint64_t rid = a.id("record_id");
    const Day from = a.day("valid_from");
    const Day to = a.opt_day("valid_to").value_or(kOpenValidEnd);
    const std::string payload = a.str("payload");
    auto r = s.correct(ext, rid, from, to, payload);
    if (!r.ok()) return Fail(r.status());
    Value::Array ids;
    std::string text = "OK " + std::to_string(r.value().size()) + " new version(s):";
    for (auto v : r.value()) {
      ids.push_back(Id(v));
      text += " " + std::to_string(v);
    }
    return Ok(Value::MakeObject({{"version_ids", Value::MakeArray(std::move(ids))}}), text);
  }
  if (op == "read_current" || op == "read_valid_at") {
    const std::string ext = a.str("external_id");
    const std::uint64_t rid = a.id("record_id");
    auto r = op == "read_current" ? s.read_current(ext, rid) : s.read_valid_at(ext, rid, a.day("v"));
    if (!r.ok()) return Fail(r.status());
    return Ok(Value::MakeObject({{"versions", Value::MakeArray({VersionJson(r.value())})}}), VersionText(r.value()));
  }
  if (op == "read_known_at" || op == "read_bitemporal" || op == "history") {
    const std::string ext = a.str("external_id");
    const std::uint64_t rid = a.id("record_id");
    const Day v = op == "read_bitemporal" ? a.day("v") : 0;
    const TxTime k = op == "history" ? 0 : a.tx("k");
    auto r = op == "history"         ? s.history(ext, rid)
             : op == "read_known_at" ? s.read_known_at(ext, rid, k)
                                     : s.read_bitemporal(ext, rid, v, k);
    if (!r.ok()) return Fail(r.status());
    Value::Array vs;
    std::string text = std::to_string(r.value().size()) + " version(s)";
    for (const Version& v : r.value()) {
      vs.push_back(VersionJson(v));
      text += "\n" + VersionText(v);
    }
    return Ok(Value::MakeObject({{"versions", Value::MakeArray(std::move(vs))}}), text);
  }
  if (op == "set_retention") {
    const std::string ext = a.str("external_id");
    const std::uint64_t rid = a.id("record_id");
    Status st = s.set_retention(ext, rid, a.day("retention_until"));
    if (!st.ok()) return Fail(st);
    return Ok(Value::MakeObject({}), "OK");
  }
  if (op == "place_hold") {
    const std::string scope = a.str("scope");
    if (scope != "SUBJECT" && scope != "RECORD") throw Usage{"scope must be SUBJECT or RECORD, got \"" + scope + "\""};
    const bool rec = scope == "RECORD";
    if (rec && !a.find("record_id")) throw Usage{"scope RECORD needs record_id"};
    if (!rec && a.find("record_id")) throw Usage{"scope SUBJECT takes no record_id"};
    const std::string ext = a.str("external_id");
    const std::uint64_t rid = rec ? a.id("record_id") : 0;
    auto r = s.place_hold(ext, rec ? values::HoldScope::kRecord : values::HoldScope::kSubject, rid);
    if (!r.ok()) return Fail(r.status());
    return Ok(Value::MakeObject({{"hold_id", Id(r.value())}}), "OK hold_id " + std::to_string(r.value()));
  }
  if (op == "release_hold") {
    Status st = s.release_hold(static_cast<std::int64_t>(a.id("hold_id")));
    if (!st.ok()) return Fail(st);
    return Ok(Value::MakeObject({}), "OK");
  }
  if (op == "request_erasure") {
    StopAfter stop = StopAfter::kNone;
    if (a.find("stop_after")) {
      if (a.str("stop_after") != "block") throw Usage{"stop_after must be \"block\""};
      stop = StopAfter::kBlock;
    }
    auto r = s.request_erasure(a.str("external_id"), stop);
    if (!r.ok()) return Fail(r.status());
    return Ok(Value::MakeObject({{"request_id", Id(r.value())}}), "OK request_id " + std::to_string(r.value()));
  }
  if (op == "resume_erasure" || op == "cancel_erasure") {
    const auto id = static_cast<std::int64_t>(a.id("request_id"));
    Status st = op == "resume_erasure" ? s.resume_erasure(id) : s.cancel_erasure(id);
    if (!st.ok()) return Fail(st);
    return Ok(Value::MakeObject({}), "OK");
  }
  if (op == "erasure_status") {
    auto r = s.erasure_status(static_cast<std::int64_t>(a.id("request_id")));
    if (!r.ok()) return Fail(r.status());
    std::string text;
    Value v = StatusJson(ctx, r.value(), &text);
    return Ok(std::move(v), text);
  }
  if (op == "list_requests") {
    auto r = s.ListErasureRequests();
    if (!r.ok()) return Fail(r.status());
    Value::Array out;
    std::string text = std::to_string(r.value().size()) + " request(s)";
    for (const auto& e : r.value()) {
      out.push_back(StatusJson(ctx, e, nullptr));
      text += "\nrequest " + std::to_string(e.request_id) + " " + values::RequestStateName(e.q.state);
    }
    return Ok(Value::MakeObject({{"requests", Value::MakeArray(std::move(out))}}), text);
  }
  if (op == "status_by_token") {
    auto r = s.status_by_token(ParseToken(a.str("token")));
    if (!r.ok()) return Fail(r.status());
    const TokenStatus& t = r.value();
    Value::Object o{{"status", Str(t.kind == TokenStatus::Kind::kErased ? "ERASED" : "ACTIVE")}};
    std::string text = t.kind == TokenStatus::Kind::kErased ? "ERASED" : "ACTIVE";
    if (t.kind == TokenStatus::Kind::kErased) {
      o["request_id"] = Id(t.request_id);
      o["state"] = Str(values::RequestStateName(t.state));
      o["erased_at"] = t.erased_at ? Int(*t.erased_at) : Value::Null();
      o["versions_erased"] = t.versions_erased ? UInt(*t.versions_erased) : Value::Null();
      text += " request " + std::to_string(t.request_id) + " state " + values::RequestStateName(t.state);
      if (t.erased_at) text += " erased_at " + FormatTx(*t.erased_at);
      if (t.versions_erased) text += " versions_erased " + std::to_string(*t.versions_erased);
    }
    return Ok(Value::MakeObject(std::move(o)), text);
  }
  if (op == "verify_log") {
    auto r = s.verify_log();
    if (!r.ok()) return Fail(r.status());
    const VerifyResult& v = r.value();
    Value::Object o{{"outcome", Str(VerifyOutcomeName(v.outcome))},
                    {"ok", Value::Bool(v.ok())},
                    {"events", UInt(v.events)},
                    {"seq", v.ok() ? Value::Null() : UInt(v.seq)},
                    {"detail", Str(v.detail)}};
    std::string text = v.ok() ? "OK (" + std::to_string(v.events) + " events, chain and checkpoint match)"
                              : std::string(VerifyOutcomeName(v.outcome)) + " at seq " + std::to_string(v.seq) +
                                    (v.detail.empty() ? "" : " (" + v.detail + ")");
    Response resp = Ok(Value::MakeObject(std::move(o)), text);
    if (!v.ok()) {  // a tampered log is a result, not a usage error; the CLI exits 1
      resp.code = Code::kError;
      resp.message = text;
    }
    return resp;
  }
  if (op == "inspect_files") {
    const FileCheckResult r = s.inspect_files(ParseToken(a.str("token")));
    std::string text = std::string(FileCheckOutcomeName(r.outcome)) + "  hits " + std::to_string(r.hits) +
                       "  files_scanned " + std::to_string(r.files_scanned) + "  entries_scanned " +
                       std::to_string(r.entries_scanned) +
                       (r.external_id_checked ? "  external_id checked" : "  external_id not known to this process");
    return Ok(FileCheckJson(r), text);
  }
  if (op == "advance_clock") {
    if (!ctx.sim) return Fail(Status::Error("advance_clock needs --clock sim"));
    std::int64_t days = 0;
    if (a.find("to")) {
      days = static_cast<std::int64_t>(a.day("to")) - ctx.sim->day();
      if (days < 1) throw Usage{"to must be after today (" + FormatDay(ctx.sim->day()) + ")"};
    } else {
      days = a.integer("days", 1, 36500);
    }
    auto r = s.advance_clock(*ctx.sim, static_cast<std::int32_t>(days));
    if (!r.ok()) return Fail(r.status());
    Status saved = SaveSimDay(ctx.log_dir, r.value());
    if (!saved.ok()) return Fail(saved);
    return Ok(Value::MakeObject({{"today", DayValue(r.value())}}), "OK today " + FormatDay(r.value()));
  }
  if (op == "clock_now") {
    const Day d = ctx.clock->today();
    return Ok(Value::MakeObject({{"today", DayValue(d)}, {"simulated", Value::Bool(ctx.sim != nullptr)}}),
              "today " + FormatDay(d) + (ctx.sim ? " (simulated)" : " (real)"));
  }
  if (op == "describe_subject") {
    const std::string ext = a.str("external_id");
    auto r = s.describe_subject(ext);
    if (!r.ok()) return Fail(r.status());
    Value::Array recs, holds;
    std::string text = ext + "  token " + keys::TokenHex(r.value().token);
    for (const auto& rec : r.value().records) {
      recs.push_back(Value::MakeObject({{"record_id", Id(rec.record_id)},
                                        {"retention_until", DayValue(rec.retention_until)},
                                        {"policy_class", Int(rec.policy_class)}}));
      text += "\nrecord " + std::to_string(rec.record_id) + "  retention_until " + FormatDay(rec.retention_until) +
              "  policy_class " + std::to_string(rec.policy_class);
    }
    for (const auto& [id, h] : r.value().holds) {
      holds.push_back(Value::MakeObject({{"hold_id", Id(id)},
                                         {"scope", Str(values::HoldScopeName(h.scope))},
                                         {"record_id", h.scope == values::HoldScope::kRecord ? Id(h.record_id) : Value::Null()},
                                         {"placed_at", TxValue(h.placed_at)},
                                         {"released_at", TxValue(h.released_at)},
                                         {"active", Value::Bool(h.active())}}));
      text += "\nhold " + std::to_string(id) + "  " + values::HoldScopeName(h.scope) + (h.active() ? "  active" : "  released");
    }
    return Ok(Value::MakeObject({{"external_id", Str(ext)},
                                 {"token", Str(keys::TokenHex(r.value().token))},
                                 {"records", Value::MakeArray(std::move(recs))},
                                 {"holds", Value::MakeArray(std::move(holds))}}),
              text);
  }
  if (op == "audit_events") {
    const std::uint64_t after = a.find("after_seq") ? static_cast<std::uint64_t>(a.integer("after_seq", 0, INT64_MAX)) : 0;
    const std::int64_t limit = a.find("limit") ? a.integer("limit", 1, 100000) : 1000;
    std::ifstream f(AuditLogPath(ctx.log_dir));
    Value::Array events;
    std::uint64_t n = 0;
    for (std::string line; std::getline(f, line) && static_cast<std::int64_t>(events.size()) < limit;) {
      ++n;
      if (n <= after) continue;
      auto p = json::Parse(line);
      // A line that no longer parses (tampered) is returned raw so a console can show it.
      events.push_back(p.ok() && p.value().is_object()
                           ? p.value()
                           : Value::MakeObject({{"line", UInt(n)}, {"raw", Str(line)}, {"malformed", Value::Bool(true)}}));
    }
    const std::size_t count = events.size();
    return Ok(Value::MakeObject({{"events", Value::MakeArray(std::move(events))}}), std::to_string(count) + " event(s)");
  }
  if (op == "statistics") {
    auto p = json::Parse(s.StatisticsJson());
    if (!p.ok()) return Fail(p.status());
    return Ok(p.value(), s.StatisticsJson());
  }
  if (op == "cleanup_pause") {
    const bool paused = a.flag("paused", true);
    s.SetCleanupPaused(paused);
    return Ok(Value::MakeObject({{"paused", Value::Bool(paused)}}), paused ? "cleanup paused" : "cleanup running");
  }
  throw Usage{"unknown op \"" + op + "\""};
}

}  // namespace

const char* const* OpNames() { return kOps; }

std::string FormatTx(TxTime t) {
  const std::int64_t day = t >= 0 ? t / kMicrosPerDay : -((-t + kMicrosPerDay - 1) / kMicrosPerDay);
  std::int64_t rem = t - day * kMicrosPerDay;
  const std::int64_t us = rem % 1'000'000;
  rem /= 1'000'000;
  char buf[64];
  std::snprintf(buf, sizeof buf, "%sT%02lld:%02lld:%02lld.%06lldZ", FormatDay(static_cast<Day>(day)).c_str(),
                static_cast<long long>(rem / 3600), static_cast<long long>(rem / 60 % 60),
                static_cast<long long>(rem % 60), static_cast<long long>(us));
  return buf;
}

Value Response::ToJson() const {
  return Value::MakeObject({{"ok", Value::Bool(code == Code::kOk)},
                            {"status", Str(usage_error ? "USAGE" : CodeName(code))},
                            {"message", Str(message)},
                            {"result", result},
                            {"text", Str(text)}});
}

Response Execute(Context& ctx, const std::string& op, const json::Value::Object& args) {
  try {
    return Run(ctx, op, Args(args));
  } catch (const Usage& u) {
    Response r;
    r.code = Code::kError;
    r.usage_error = true;
    r.message = u.message;
    r.text = "usage error: " + u.message;
    return r;
  }
}

Result<Day> LoadSimDay(const std::string& log_dir, Day default_day) {
  std::ifstream f(std::filesystem::path(log_dir) / "sim_clock");
  if (!f) return default_day;
  std::string line;
  std::getline(f, line);
  auto d = ParseDay(line);
  if (!d.ok()) return Status::Error("bad " + log_dir + "/sim_clock: " + d.status().message());
  return d.value();
}

Status SaveSimDay(const std::string& log_dir, Day day) {
  namespace fs = std::filesystem;
  std::error_code ec;
  fs::create_directories(log_dir, ec);
  const fs::path tmp = fs::path(log_dir) / "sim_clock.tmp", dst = fs::path(log_dir) / "sim_clock";
  {
    std::ofstream f(tmp, std::ios::trunc);
    f << FormatDay(day) << "\n";
    f.flush();
    if (!f) return Status::Error("cannot write " + tmp.string());
  }
  fs::rename(tmp, dst, ec);
  if (ec) return Status::Error("cannot rename " + tmp.string() + ": " + ec.message());
  return Status::Ok();
}

}  // namespace forgetlsm::cli
