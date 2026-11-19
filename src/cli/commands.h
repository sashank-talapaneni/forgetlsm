// One executor for the CLI and serve (spec section 10, docs/protocol.md, ADR-19).
//
// Execute(ctx, op, args) runs one operation of spec section 3 (plus the console helpers
// of ADR-19) and returns the status, a JSON result and the CLI's human-readable text.
// The CLI maps its command words to an op and args; serve reads them from a JSON line.
// Both print the same text, so the presenter mode shows exactly what the CLI prints.
#pragma once
#include <cstdint>
#include <string>

#include "engine/clock.h"
#include "engine/json.h"
#include "engine/store.h"

namespace forgetlsm::cli {

struct Context {
  Store* store = nullptr;
  SimClock* sim = nullptr;  // null with --clock real
  const Clock* clock = nullptr;
  std::string db_dir, keys_dir, log_dir;
  bool encrypt = true;
  bool prioritized = true;
};

struct Response {
  Code code = Code::kOk;
  bool usage_error = false;  // bad or missing argument (CLI exit status 2)
  std::string message;       // error text
  json::Value result;        // null on error
  std::string text;          // what the CLI prints (no trailing newline)
  // {"ok":..,"status":"OK","message":..,"result":..,"text":..} (keys sorted, compact)
  json::Value ToJson() const;
};

// op: insert_record, correct, read_current, read_valid_at, read_known_at, read_bitemporal,
// history, set_retention, place_hold, release_hold, request_erasure, resume_erasure,
// erasure_status, cancel_erasure, status_by_token, verify_log, inspect_files,
// advance_clock, and the console helpers clock_now, describe_subject, list_requests,
// audit_events, statistics, cleanup_pause.
Response Execute(Context& ctx, const std::string& op, const json::Value::Object& args);

// Every op name above, for usage text and the protocol tests.
const char* const* OpNames();

// Transaction time as "YYYY-MM-DDTHH:MM:SS.ffffffZ" (UTC).
std::string FormatTx(TxTime t);
// Simulated-clock day persisted in <log_dir>/sim_clock between processes (ADR-19).
Result<Day> LoadSimDay(const std::string& log_dir, Day default_day);
Status SaveSimDay(const std::string& log_dir, Day day);

}  // namespace forgetlsm::cli
