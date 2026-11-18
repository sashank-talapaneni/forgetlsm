// Seeded random operation generator for differential and invariant tests (T1, T3).
//
// Produces insert_record, correct and clock-advance operations. It never looks at the
// model or the store: records are referenced by the seq of the insert that created
// them (as in traces, ADR-3), and the generator keeps its own list of valid-time days
// it has used per record so it can aim corrections at existing boundaries (nested,
// adjacent, identical, open-ended, spanning). A small share of operations are
// deliberately invalid; `expected` says which result the generator intends.
//
// The sequence depends only on (seed, options): std::mt19937_64 is fully specified by
// the C++ standard and the generator does its own range reduction, so it does not
// depend on the standard library's distributions.
#pragma once

#include <cstdint>
#include <random>
#include <string>
#include <vector>

#include "engine/clock.h"
#include "engine/status.h"

namespace forgetlsm {

enum class OpKind { kInsert, kCorrect, kAdvanceClock };

enum class OpShape {
  kNone,              // inserts and clock advances
  kRandom,            // random [a, e) inside the day span
  kNested,            // strictly inside two neighbouring boundaries
  kAdjacent,          // starts or ends exactly at a boundary
  kIdentical,         // exactly two neighbouring boundaries, often with the same payload
  kOpenEnd,           // [a, open end)
  kSpanning,          // from below the first boundary to above the last
  kErrUnknownRecord,  // record_ref 0: a record that never exists -> NOT_FOUND
  kErrWrongSubject,   // an existing record under another subject's ID -> NOT_FOUND
  kErrInterval,       // valid_from >= valid_to -> INVALID_INTERVAL
};
const char* OpShapeName(OpShape shape);

struct GenOp {
  std::uint64_t seq = 0;  // 1, 2, 3, ...
  OpKind kind = OpKind::kInsert;
  OpShape shape = OpShape::kNone;
  std::string external_id;
  std::uint64_t record_ref = 0;  // seq of the creating insert; 0 = never exists
  Day valid_from = 0;
  Day valid_to = kOpenValidEnd;  // correct only
  Day retention_until = 0;       // insert only
  std::uint8_t policy_class = 0;  // insert only
  std::string payload;
  std::int32_t days = 0;  // clock advance only
  Code expected = Code::kOk;

  // One deterministic line, e.g. "7 correct nested S000003 ref=2 [20850,20860) 'v7-ab' expect OK".
  std::string ToString() const;
};

struct OpGenOptions {
  int num_subjects = 8;                         // external IDs S000001 .. S00000N
  Day base_day = DayFromCivil(2027, 1, 1);      // valid days come from [base_day, base_day + span_days)
  int span_days = 365;
  int insert_percent = 15;
  int advance_percent = 5;
  int error_percent = 3;
  int same_payload_percent = 30;                // identical-shape corrections reusing the payload
  int max_advance_days = 3;
};

class OpGenerator {
 public:
  explicit OpGenerator(std::uint64_t seed, OpGenOptions options = {});
  GenOp next();

 private:
  struct RecordInfo {
    std::uint64_t ref = 0;
    int subject = 0;
    std::vector<Day> boundaries;  // sorted, unique, finite days used for this record
    std::string last_payload;
  };

  std::uint64_t Draw(std::uint64_t n);  // uniform-ish in [0, n), n >= 1
  int Percent() { return static_cast<int>(Draw(100)); }
  Day RandomDay() { return options_.base_day + static_cast<Day>(Draw(options_.span_days)); }
  std::string SubjectId(int index) const;
  std::string NewPayload(std::uint64_t seq);
  void AddBoundary(RecordInfo& r, Day d);
  GenOp MakeInsert(GenOp op);
  GenOp MakeCorrect(GenOp op);
  GenOp MakeError(GenOp op);

  OpGenOptions options_;
  std::mt19937_64 rng_;
  std::uint64_t seq_ = 0;
  std::vector<RecordInfo> records_;
};

}  // namespace forgetlsm
