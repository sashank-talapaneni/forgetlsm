// Applies generated operations (engine/opgen.h) to the reference model. Prompt 3 adds
// the same for the RocksDB store and compares the two.
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "engine/clock.h"
#include "engine/model.h"
#include "engine/opgen.h"
#include "engine/status.h"

namespace forgetlsm {

struct OpOutcome {
  Status status;
  std::vector<std::uint64_t> ids;  // record_id for inserts, new version ids for corrections

  std::string ToString() const {
    std::string out = status.ToString();
    for (std::uint64_t id : ids) out += " " + std::to_string(id);
    return out;
  }
};

class ModelDriver {
 public:
  ModelDriver(SimClock& clock, ReferenceModel& model) : clock_(clock), model_(model) {}

  // record_ref -> record_id; ref 0 (or an unknown ref) maps to 0, which no record has.
  std::uint64_t RecordId(std::uint64_t ref) const {
    auto it = ref_to_id_.find(ref);
    return it == ref_to_id_.end() ? 0 : it->second;
  }
  const std::map<std::uint64_t, std::uint64_t>& refs() const { return ref_to_id_; }

  OpOutcome Apply(const GenOp& op) {
    OpOutcome out;
    switch (op.kind) {
      case OpKind::kInsert: {
        auto r = model_.insert_record(op.external_id, op.valid_from, op.payload,
                                      op.retention_until, op.policy_class);
        if (r.ok()) {
          ref_to_id_[op.seq] = r.value();
          out.ids.push_back(r.value());
        } else {
          out.status = r.status();
        }
        break;
      }
      case OpKind::kCorrect: {
        auto r = model_.correct(op.external_id, RecordId(op.record_ref), op.valid_from,
                                op.valid_to, op.payload);
        if (r.ok()) {
          out.ids = r.value();
        } else {
          out.status = r.status();
        }
        break;
      }
      case OpKind::kAdvanceClock:
        out.status = clock_.advance_days(op.days);
        break;
    }
    return out;
  }

 private:
  SimClock& clock_;
  ReferenceModel& model_;
  std::map<std::uint64_t, std::uint64_t> ref_to_id_;
};

}  // namespace forgetlsm
