// forgetlsm command-line interface (spec section 10, ADR-19, docs/protocol.md).
//
// Every command opens the store, runs one operation through cli::Execute (shared with
// serve), waits until the erasure worker and the cleanup scheduler are idle, persists the
// simulated clock, and closes the store. So each invocation is also a restart.
// Exit status: 0 OK, 1 the operation returned a non-OK status, 2 usage or setup error.
#include <cstring>
#include <iostream>
#include <map>
#include <string>
#include <vector>

#include "cli/commands.h"
#include "engine/version.h"

using namespace forgetlsm;
using json::Value;

namespace {

const char kUsage[] =
    "usage: forgetlsm --db DIR --keys DIR --log DIR [--clock real|sim] [--encrypt on|off]\n"
    "                 [--cleanup background|prioritized] [--json] [--hold-cleanup]\n"
    "                 [--sim-start YYYY-MM-DD] [--cleanup-deadline-s N] COMMAND [ARGS]\n"
    "       forgetlsm --version | --help\n"
    "\n"
    "commands (dates are YYYY-MM-DD; k is microseconds or a date = its midnight UTC):\n"
    "  insert --ext ID --valid-from D --retention-until D --payload TEXT [--policy-class 0|1]\n"
    "  correct --ext ID --record RID --valid-from D [--valid-to D] --payload TEXT\n"
    "  read --mode current|valid|known|bitemporal|history --ext ID --record RID [--v D] [--k K]\n"
    "  retention set --ext ID --record RID --until D\n"
    "  hold place --ext ID --scope SUBJECT|RECORD [--record RID]\n"
    "  hold release HOLD_ID\n"
    "  erase request ID [--stop-after block] | erase resume REQUEST_ID\n"
    "  erase status REQUEST_ID | erase cancel REQUEST_ID | erase list\n"
    "  token-status TOKEN_HEX       ERASED / ACTIVE / NOT_FOUND by token\n"
    "  verify-log                   check the audit hash chain and checkpoint\n"
    "  inspect-files TOKEN_HEX      run the SST/WAL file check for a token\n"
    "  clock advance --days N | --to D      (--clock sim only)\n"
    "  clock show\n"
    "  describe ID                  token, records, retention and holds of a subject\n"
    "  log events [--after-seq N] [--limit N]\n"
    "  stats                        engine statistics JSON\n"
    "  cleanup pause | cleanup run  hold or release the cleanup scheduler (this process)\n"
    "  serve                        JSON lines on stdin/stdout (docs/protocol.md)\n"
    "  session                      one engine process, many commands: each stdin line is a\n"
    "                               JSON array of command words; output ends with @@end RC\n"
    "\n"
    "--hold-cleanup keeps the cleanup scheduler paused for this invocation (requests stay\n"
    "CLEANUP_PENDING); the next invocation without it runs the cleanup job.\n"
    "--cleanup-deadline-s N sets D_cleanup (spec D13) for requests authorized by this\n"
    "invocation: deadline = authorization (real time) + N seconds; default 5, N in 1..86400.\n";

int Usage(const std::string& why) {
  std::cerr << "forgetlsm: " << why << "\n" << kUsage;
  return 2;
}

// --flag spellings accepted for each argument name.
const std::map<std::string, std::string> kFlagArgs = {
    {"--ext", "external_id"},         {"--external-id", "external_id"}, {"--record", "record_id"},
    {"--record-id", "record_id"},     {"--valid-from", "valid_from"},   {"--valid-to", "valid_to"},
    {"--retention-until", "retention_until"}, {"--until", "retention_until"}, {"--policy-class", "policy_class"},
    {"--payload", "payload"},         {"--v", "v"},                     {"--k", "k"},
    {"--scope", "scope"},             {"--hold", "hold_id"},            {"--hold-id", "hold_id"},
    {"--request", "request_id"},      {"--request-id", "request_id"},   {"--token", "token"},
    {"--days", "days"},               {"--to", "to"},                   {"--stop-after", "stop_after"},
    {"--after-seq", "after_seq"},     {"--limit", "limit"},             {"--mode", "mode"}};

struct Global {
  std::string db, keys, log, clock = "real", encrypt = "on", cleanup = "prioritized", sim_start = "2027-01-01";
  std::string cleanup_deadline_s;  // empty: StoreOptions default (5 s)
  bool json = false, hold_cleanup = false;
};

// Maps command words + their arguments to (op, args). Returns an error text on failure.
std::string ParseCommand(const std::vector<std::string>& w, std::string* op, Value::Object* args) {
  if (w.empty()) return "missing COMMAND";
  std::vector<std::string> pos;
  for (std::size_t i = 0; i < w.size(); ++i) {
    if (w[i].rfind("--", 0) == 0) {
      auto f = kFlagArgs.find(w[i]);
      if (f == kFlagArgs.end()) return "unknown option " + w[i];
      if (i + 1 >= w.size()) return "missing value for " + w[i];
      (*args)[f->second] = Value::String(w[++i]);
    } else {
      pos.push_back(w[i]);
    }
  }
  auto need = [&](std::size_t n, const char* name) -> std::string {
    if (pos.size() == n + 1) {
      (*args)[name] = Value::String(pos[n]);
      return "";
    }
    if (pos.size() == n && args->count(name)) return "";
    return pos.size() > n + 1 ? "too many arguments" : std::string("missing ") + name;
  };
  auto none = [&](std::size_t n) -> std::string { return pos.size() == n ? "" : "too many arguments"; };
  const std::string c = pos.empty() ? "" : pos[0];
  const std::string sub = pos.size() > 1 ? pos[1] : "";
  if (c == "insert") return *op = "insert_record", none(1);
  if (c == "correct") return *op = "correct", none(1);
  if (c == "read") {
    auto m = args->find("mode");
    const std::string mode = m == args->end() ? "" : m->second.as_string();
    static const std::map<std::string, std::string> modes = {{"current", "read_current"}, {"valid", "read_valid_at"},
                                                             {"known", "read_known_at"},  {"bitemporal", "read_bitemporal"},
                                                             {"history", "history"}};
    auto it = modes.find(mode);
    if (it == modes.end()) return "read needs --mode current|valid|known|bitemporal|history";
    args->erase("mode");
    return *op = it->second, none(1);
  }
  if (args->count("mode")) return "--mode is only for read";
  if (c == "retention" && sub == "set") return *op = "set_retention", none(2);
  if (c == "hold" && sub == "place") return *op = "place_hold", none(2);
  if (c == "hold" && sub == "release") return *op = "release_hold", need(2, "hold_id");
  if (c == "erase") {
    if (sub == "request") return *op = "request_erasure", need(2, "external_id");
    if (sub == "resume") return *op = "resume_erasure", need(2, "request_id");
    if (sub == "status") return *op = "erasure_status", need(2, "request_id");
    if (sub == "cancel") return *op = "cancel_erasure", need(2, "request_id");
    if (sub == "list") return *op = "list_requests", none(2);
    return "erase needs request|resume|status|cancel|list";
  }
  if (c == "token-status") return *op = "status_by_token", need(1, "token");
  if (c == "verify-log") return *op = "verify_log", none(1);
  if (c == "inspect-files") return *op = "inspect_files", need(1, "token");
  if (c == "clock" && sub == "advance") return *op = "advance_clock", none(2);
  if (c == "clock" && sub == "show") return *op = "clock_now", none(2);
  if (c == "describe") return *op = "describe_subject", need(1, "external_id");
  if (c == "log" && sub == "events") return *op = "audit_events", none(2);
  if (c == "stats") return *op = "statistics", none(1);
  if (c == "cleanup" && (sub == "pause" || sub == "run")) {
    (*args)["paused"] = Value::Bool(sub == "pause");
    return *op = "cleanup_pause", none(2);
  }
  return "unknown command \"" + (pos.empty() ? w[0] : c + (sub.empty() ? "" : " " + sub)) + "\"";
}

// serve: one JSON object per line in, one JSON line out (docs/protocol.md).
int Serve(cli::Context& ctx) {
  for (std::string line; std::getline(std::cin, line);) {
    if (line.find_first_not_of(" \t\r") == std::string::npos) continue;
    Value id = Value::Null();
    cli::Response r;
    auto parsed = json::Parse(line);
    if (!parsed.ok() || !parsed.value().is_object()) {
      r.code = Code::kError;
      r.usage_error = true;
      r.message = parsed.ok() ? "a request must be a JSON object" : parsed.status().message();
      r.text = "usage error: " + r.message;
    } else {
      Value::Object args = parsed.value().as_object();
      if (auto it = args.find("id"); it != args.end()) {
        id = it->second;
        args.erase(it);
      }
      bool wait = true;
      if (auto it = args.find("wait"); it != args.end()) {
        wait = !(it->second.is_bool() && !it->second.as_bool());
        args.erase(it);
      }
      auto opv = args.find("op");
      if (opv == args.end() || !opv->second.is_string()) {
        r.code = Code::kError;
        r.usage_error = true;
        r.message = "missing \"op\"";
        r.text = "usage error: " + r.message;
      } else {
        const std::string op = opv->second.as_string();
        args.erase(opv);
        r = cli::Execute(ctx, op, args);
        if (wait) ctx.store->WaitForErasureIdle();
      }
    }
    Value out = r.ToJson();
    Value::Object o = out.as_object();
    o["id"] = id;
    std::cout << json::Canonical(Value::MakeObject(std::move(o))) << "\n" << std::flush;
  }
  return 0;
}

// session: each stdin line is a JSON array of CLI command words (optionally starting with
// "--json"); prints the command's output and then "@@end RC" (ADR-20).
int Session(cli::Context& ctx) {
  for (std::string line; std::getline(std::cin, line);) {
    if (line.find_first_not_of(" \t\r") == std::string::npos) continue;
    std::vector<std::string> words;
    std::string err;
    auto parsed = json::Parse(line);
    if (!parsed.ok() || parsed.value().kind() != Value::Kind::kArray) {
      err = "a session line must be a JSON array of strings";
    } else {
      for (const Value& w : parsed.value().as_array()) {
        if (!w.is_string()) err = "a session line must be a JSON array of strings";
        else words.push_back(w.as_string());
      }
    }
    bool as_json = false;
    if (!words.empty() && words[0] == "--json") {
      as_json = true;
      words.erase(words.begin());
    }
    std::string op;
    Value::Object args;
    if (err.empty()) err = ParseCommand(words, &op, &args);
    int rc = 2;
    if (!err.empty()) {
      std::cout << "usage error: " << err << "\n";
    } else {
      cli::Response r = cli::Execute(ctx, op, args);
      ctx.store->WaitForErasureIdle();
      if (as_json) std::cout << json::Canonical(r.ToJson()) << "\n";
      else std::cout << r.text << "\n";
      rc = r.usage_error ? 2 : r.code == Code::kOk ? 0 : 1;
    }
    std::cout << "@@end " << rc << "\n" << std::flush;
  }
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc == 2 && std::strcmp(argv[1], "--version") == 0) {
    std::cout << "forgetlsm " << version() << "\n";
    return 0;
  }
  if (argc == 2 && (std::strcmp(argv[1], "--help") == 0 || std::strcmp(argv[1], "-h") == 0)) {
    std::cout << kUsage;
    return 0;
  }
  if (argc == 1) {
    std::cerr << kUsage;
    return 2;
  }
  Global g;
  std::vector<std::string> words;
  int i = 1;
  for (; i < argc; ++i) {
    const std::string a = argv[i];
    if (a.rfind("--", 0) != 0) break;  // the command starts
    auto value = [&](std::string* dst) -> bool {
      if (i + 1 >= argc) return false;
      *dst = argv[++i];
      return true;
    };
    bool ok = true;
    if (a == "--db") ok = value(&g.db);
    else if (a == "--keys") ok = value(&g.keys);
    else if (a == "--log") ok = value(&g.log);
    else if (a == "--clock") ok = value(&g.clock);
    else if (a == "--encrypt") ok = value(&g.encrypt);
    else if (a == "--cleanup") ok = value(&g.cleanup);
    else if (a == "--sim-start") ok = value(&g.sim_start);
    else if (a == "--cleanup-deadline-s") ok = value(&g.cleanup_deadline_s);
    else if (a == "--json") g.json = true;
    else if (a == "--hold-cleanup") g.hold_cleanup = true;
    else return Usage("unknown option " + a);
    if (!ok) return Usage("missing value for " + a);
  }
  for (; i < argc; ++i) words.emplace_back(argv[i]);
  if (g.db.empty() || g.keys.empty() || g.log.empty()) return Usage("--db, --keys and --log are required");
  if (g.clock != "real" && g.clock != "sim") return Usage("--clock must be real or sim");
  if (g.encrypt != "on" && g.encrypt != "off") return Usage("--encrypt must be on or off");
  if (g.cleanup != "background" && g.cleanup != "prioritized") return Usage("--cleanup must be background or prioritized");
  std::int64_t deadline_s = 0;
  if (!g.cleanup_deadline_s.empty()) {
    const std::string& d = g.cleanup_deadline_s;
    const bool digits = d.size() <= 5 && d.find_first_not_of("0123456789") == std::string::npos;
    if (digits) deadline_s = std::stoll(d);
    if (!digits || deadline_s < 1 || deadline_s > 86400) return Usage("--cleanup-deadline-s must be an integer 1..86400");
  }
  const bool serve = words.size() == 1 && words[0] == "serve";
  const bool session = words.size() == 1 && words[0] == "session";
  std::string op;
  Value::Object args;
  if (!serve && !session) {
    std::string err = ParseCommand(words, &op, &args);
    if (!err.empty()) return Usage(err);
  }
  auto start = ParseDay(g.sim_start);
  if (!start.ok()) return Usage("--sim-start must be a date YYYY-MM-DD");

  // Clock: the simulated day persists in <log>/sim_clock between invocations (ADR-19).
  RealClock real;
  std::unique_ptr<SimClock> sim;
  if (g.clock == "sim") {
    auto d = cli::LoadSimDay(g.log, start.value());
    if (!d.ok()) {
      std::cerr << "forgetlsm: " << d.status().ToString() << "\n";
      return 2;
    }
    sim = std::make_unique<SimClock>(d.value());
  }
  const Clock& clock = sim ? static_cast<const Clock&>(*sim) : real;
  TxTimeSource tx(clock);
  StoreOptions o;
  o.encrypt = g.encrypt == "on";
  if (o.encrypt) o.keys_dir = g.keys;
  o.cleanup = g.cleanup == "background" ? CleanupMode::kBackground : CleanupMode::kPrioritized;
  o.log_dir = g.log;
  o.cleanup_start_paused = g.hold_cleanup;
  if (deadline_s > 0) o.cleanup_deadline_us = deadline_s * 1'000'000;
  if (serve || session) {
    o.filecheck_poll_ms = 1000;                      // A, B: poll once per second
    if (!sim) o.recheck_poll_ms = 1000;             // real clock: days pass by themselves
  }
  auto opened = Store::Open(g.db, true, clock, tx, nullptr, o);
  if (!opened.ok()) {
    std::cerr << "forgetlsm: open: " << opened.status().ToString() << "\n";
    return 2;
  }
  std::unique_ptr<Store> store = std::move(opened).value();
  if (sim) {
    Status st = cli::SaveSimDay(g.log, sim->day());
    if (!st.ok()) std::cerr << "forgetlsm: " << st.ToString() << "\n";
  }
  cli::Context ctx;
  ctx.store = store.get();
  ctx.sim = sim.get();
  ctx.clock = &clock;
  ctx.db_dir = g.db;
  ctx.keys_dir = g.keys;
  ctx.log_dir = g.log;
  ctx.encrypt = o.encrypt;
  ctx.prioritized = o.cleanup == CleanupMode::kPrioritized;

  int rc = 0;
  if (serve) {
    rc = Serve(ctx);
  } else if (session) {
    store->WaitForErasureIdle();
    rc = Session(ctx);
  } else {
    // Run the operation, then let the erasure sequence (and cleanup, unless held) settle.
    // Recovery may have queued work at open (a resumed step, a cleanup job): let it settle
    // first so the command sees a resting state, then again after the command.
    store->WaitForErasureIdle();
    cli::Response r = cli::Execute(ctx, op, args);
    store->WaitForErasureIdle();
    if (g.json) {
      std::cout << json::Canonical(r.ToJson()) << "\n";
    } else if (r.usage_error) {
      std::cerr << "forgetlsm: " << r.message << "\n";
    } else {
      std::cout << r.text << "\n";
    }
    rc = r.usage_error ? 2 : r.code == Code::kOk ? 0 : 1;
  }
  Status closed = store->Close();
  if (!closed.ok()) {
    std::cerr << "forgetlsm: close: " << closed.ToString() << "\n";
    if (rc == 0) rc = 1;
  }
  return rc;
}
