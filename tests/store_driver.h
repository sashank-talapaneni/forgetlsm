// Applies generated operations (engine/opgen.h) to the RocksDB store; the counterpart
// of model_driver.h. Can close and reopen the store between operations.
#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <string>

#include "engine/clock.h"
#include "engine/opgen.h"
#include "engine/status.h"
#include "engine/store.h"
#include "model_driver.h"

namespace forgetlsm {

class StoreDriver {
 public:
  StoreDriver(SimClock& clock, TxTimeSource& tx, std::string path, StoreOptions options = {})
      : clock_(clock), tx_(tx), path_(std::move(path)), options_(std::move(options)) {}

  Status Open(bool create) {
    auto s = Store::Open(path_, create, clock_, tx_, nullptr, options_);
    if (!s.ok()) return s.status();
    store_ = std::move(s).value();
    return Status::Ok();
  }
  Status Reopen() {
    Status c = store_->Close();
    if (!c.ok()) return c;
    store_.reset();
    return Open(false);
  }
  Store& store() { return *store_; }

  std::uint64_t RecordId(std::uint64_t ref) const {
    auto it = ref_to_id_.find(ref);
    return it == ref_to_id_.end() ? 0 : it->second;
  }

  OpOutcome Apply(const GenOp& op) {
    OpOutcome out;
    switch (op.kind) {
      case OpKind::kInsert: {
        auto r = store_->insert_record(op.external_id, op.valid_from, op.payload,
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
        auto r = store_->correct(op.external_id, RecordId(op.record_ref), op.valid_from,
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
  TxTimeSource& tx_;
  std::string path_;
  StoreOptions options_;
  std::unique_ptr<Store> store_;
  std::map<std::uint64_t, std::uint64_t> ref_to_id_;
};

}  // namespace forgetlsm
