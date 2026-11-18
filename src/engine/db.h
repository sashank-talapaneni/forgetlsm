// RocksDB wrapper: the four column families of spec section 2 with the pinned options
// of the Evaluation measurement protocol (spec D20, docs/decisions.md ADR-6).
//
// Every option is set in pinned_options() (db.cpp), one comment per option.
// DescribePinnedOptions() lists them for printing and for the environment manifest.
#pragma once

#include <rocksdb/db.h>
#include <rocksdb/options.h>

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "engine/status.h"

namespace forgetlsm {

constexpr const char* kVersionsCf = "versions";
constexpr const char* kSubjectIndexCf = "subject_index";
constexpr const char* kPolicyStateCf = "policy_state";
constexpr const char* kAuditMetaCf = "audit_meta";

struct PinnedOptions {
  rocksdb::DBOptions db;
  rocksdb::ColumnFamilyOptions cf;    // the same for all four column families
  rocksdb::WriteOptions ordinary;     // inserts, corrections, policy writes
  rocksdb::WriteOptions durable;      // erasure state writes (later phases)
};

// A fresh set of pinned options (with its own 64 MiB block cache and Statistics).
PinnedOptions pinned_options(bool create_if_missing);

// (option, value) for every pinned option, in a fixed order.
std::vector<std::pair<std::string, std::string>> DescribePinnedOptions();

// RocksDB status -> Status ERROR "<context>: <rocksdb message>".
Status FromRocks(const rocksdb::Status& s, const std::string& context);

class Db {
 public:
  // Opens (or creates) the database at path with the four column families.
  static Result<std::unique_ptr<Db>> Open(const std::string& path, bool create_if_missing);
  ~Db();
  Db(const Db&) = delete;
  Db& operator=(const Db&) = delete;

  // Releases handles and closes; safe to call twice. The destructor calls it.
  Status Close();

  rocksdb::DB* raw() const { return db_; }
  rocksdb::ColumnFamilyHandle* versions() const { return cf_[0]; }
  rocksdb::ColumnFamilyHandle* subject_index() const { return cf_[1]; }
  rocksdb::ColumnFamilyHandle* policy_state() const { return cf_[2]; }
  rocksdb::ColumnFamilyHandle* audit_meta() const { return cf_[3]; }
  const rocksdb::WriteOptions& ordinary_write() const { return options_.ordinary; }
  const rocksdb::WriteOptions& durable_write() const { return options_.durable; }
  const std::string& path() const { return path_; }

  // Every RocksDB ticker (name -> count) from the enabled Statistics object.
  std::map<std::string, std::uint64_t> Statistics() const;

 private:
  Db() = default;

  std::string path_;
  PinnedOptions options_;
  rocksdb::DB* db_ = nullptr;
  rocksdb::ColumnFamilyHandle* default_cf_ = nullptr;
  rocksdb::ColumnFamilyHandle* cf_[4] = {nullptr, nullptr, nullptr, nullptr};
};

}  // namespace forgetlsm
