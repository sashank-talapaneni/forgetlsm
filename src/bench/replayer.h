// Trace replayer (spec section 10, docs/trace-schema.md, ADR-3, ADR-9): the code
// fl_bench will reuse (phase P6) and the test suite uses for T15.
//
// ParseTrace reads a JSON-lines trace and checks every rule of docs/trace-schema.md:
// header first (version 1, seed), seq = 1, 2, 3, ..., phases load -> warmup -> measure
// in that order, thread >= 0, a known op, exactly the documented args (unknown keys are
// an error), valid dates, and refs that point to an earlier line of the right op in the
// same thread or in an earlier phase. A malformed trace is rejected as a whole with
// "trace line N: <reason>".
// In deterministic mode the replayer waits for the erasure worker to go idle after every
// line, so request states are part of the deterministic outputs (T15, ADR-9 item 2).
//
// Replayer::Run replays the phases in order (every thread of a phase finishes before the
// next phase starts). Within a phase each trace thread replays its own lines in seq
// order, closed loop, timed with steady_clock (Evaluation section 4). Deterministic mode
// (ADR-9 item 2, T15) instead replays every line in seq order on one thread.
#pragma once

#include <cstdint>
#include <functional>
#include <iosfwd>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "engine/clock.h"
#include "engine/status.h"
#include "engine/store.h"

namespace forgetlsm::bench {

enum class Phase { kLoad = 0, kWarmup = 1, kMeasure = 2 };
const char* PhaseName(Phase p);

enum class TraceOpKind {
  kInsertRecord,
  kCorrect,
  kReadCurrent,
  kReadValidAt,
  kReadKnownAt,
  kReadBitemporal,
  kHistory,
  kAdvanceClock,
  kSetRetention,
  kPlaceHold,
  kReleaseHold,
  kRequestErasure,
  kResumeErasure,
  kCancelErasure,
  kErasureStatus,
  kStatusByToken,
  kVerifyLog,
  kInspectFiles,
};
const char* TraceOpName(TraceOpKind k);

struct TraceOp {
  std::uint64_t seq = 0;
  Phase phase = Phase::kLoad;
  int thread = 0;
  TraceOpKind kind = TraceOpKind::kInsertRecord;
  std::string external_id;
  std::uint64_t record_ref = 0;  // seq of the insert_record line
  Day valid_from = 0;
  Day valid_to = kOpenValidEnd;
  Day retention_until = 0;
  std::uint8_t policy_class = 0;
  std::string payload;  // the bytes stored (ADR-9 item 4)
  std::string canary;   // 32 canary bytes at the start of payload, or empty (ADR-17 item 3)
  Day v = 0;
  TxTime k = 0;
  std::int32_t days = 0;
  std::uint64_t hold_ref = 0;     // seq of the place_hold line
  std::uint64_t request_ref = 0;  // seq of the request_erasure line
  std::uint64_t subject_ref = 0;  // seq of the insert_record line that created the subject
  values::HoldScope scope = values::HoldScope::kSubject;
  bool stop_after_block = false;
};

struct Trace {
  std::uint64_t seed = 0;
  std::vector<TraceOp> ops;  // in seq order
  int threads = 0;           // 1 + the highest thread number
  // Optional header field start_day (ISO date): the simulated clock's first day. Readers
  // that do not set the clock ignore it (ADR-18).
  std::optional<Day> start_day;
};

// Payload bytes of ADR-9 item 4: [canary] + canonical JSON + hex filler to payload_size.
std::string BuildPayload(std::uint64_t seed, std::uint64_t seq, const std::string& canonical_json,
                         std::size_t payload_size, bool canary);
// A correction of a canary record (ADR-17 item 3): the record's canary (from its insert
// line) + canonical JSON + this line's filler (same PRNG rule, no canary draws).
std::string BuildPayloadWithCanary(std::uint64_t seed, std::uint64_t seq, const std::string& canonical_json,
                                   std::size_t payload_size, const std::string& canary);

Result<Trace> ParseTrace(std::istream& in);
Result<Trace> ParseTraceFile(const std::string& path);

// One replayed operation (Evaluation section 4 timing row, plus the result for T15).
struct OpRecord {
  std::uint64_t seq = 0;
  int thread = 0;
  TraceOpKind kind = TraceOpKind::kInsertRecord;
  Phase phase = Phase::kLoad;
  std::int64_t start_us = 0;    // steady_clock, from the start of Run
  std::int64_t latency_us = 0;  // steady_clock
  Code status = Code::kOk;
  std::string output;           // status and result as text (ids, versions), for T15
};

struct ReplayOptions {
  bool deterministic = false;  // every line in seq order on one thread (T15)
  // Upper bound on worker threads (0 = one per trace thread). With fewer workers than
  // trace threads, worker w replays trace threads w, w + n, ... one after another.
  unsigned max_threads = 0;
  // Called after each non-empty phase, before the next starts (fl_bench: flush and wait
  // for compaction after load, Evaluation section 4).
  std::function<void(Phase)> after_phase;
};

class Replayer {
 public:
  // The store and the simulated clock it was opened with (advance_clock moves it).
  Replayer(Store& store, SimClock& clock) : store_(store), clock_(clock) {}
  // Returns one record per line, in seq order.
  Result<std::vector<OpRecord>> Run(const Trace& trace, const ReplayOptions& options);
  // steady_clock time (us since its epoch) that OpRecord::start_us counts from, and the
  // request_id each request_erasure line got (seq -> id; 0 = failed). Valid after Run.
  std::int64_t origin_steady_us() const { return origin_us_; }
  const std::map<std::uint64_t, std::int64_t>& request_ids() const { return request_ids_; }

 private:
  Store& store_;
  SimClock& clock_;
  std::int64_t origin_us_ = 0;
  std::map<std::uint64_t, std::int64_t> request_ids_;
};

// Writes the latency CSV of Evaluation section 4: seq,thread,op,start_us,latency_us,status.
Status WriteLatencyCsv(const std::string& path, const std::vector<OpRecord>& records);

}  // namespace forgetlsm::bench
