#include "engine/db.h"

#include <rocksdb/cache.h>
#include <rocksdb/filter_policy.h>
#include <rocksdb/statistics.h>
#include <rocksdb/table.h>

namespace forgetlsm {

namespace {
constexpr std::size_t kMiB = 1u << 20;
constexpr const char* kCfNames[4] = {kVersionsCf, kSubjectIndexCf, kPolicyStateCf, kAuditMetaCf};
}  // namespace

// The single place where RocksDB options are set. Values: Evaluation tab §4
// "Pinned RocksDB options", spec D20, ADR-6. Anything not set here keeps the
// RocksDB v10.6.2 default.
PinnedOptions pinned_options(bool create_if_missing) {
  PinnedOptions p;

  // ---- database-wide ----
  p.db.create_if_missing = create_if_missing;                // new directories only when asked
  p.db.create_missing_column_families = create_if_missing;   // the four CFs come with a new DB
  p.db.max_background_jobs = 4;                              // protocol: max_background_jobs 4
  p.db.wal_compression = rocksdb::kNoCompression;            // D20: WAL compression off
  p.db.use_direct_reads = false;                             // protocol: direct I/O off
  p.db.use_direct_io_for_flush_and_compaction = false;       // protocol: direct I/O off
  p.db.rate_limiter = nullptr;                               // protocol: no rate limiter
  p.db.statistics = rocksdb::CreateDBStatistics();           // protocol: statistics enabled

  // ---- every column family ----
  p.cf.write_buffer_size = 4 * kMiB;                         // protocol: 4 MiB memtable
  p.cf.max_write_buffer_number = 2;                          // protocol: 2 memtables
  p.cf.target_file_size_base = 4 * kMiB;                     // protocol: 4 MiB SST files
  p.cf.max_bytes_for_level_base = 16 * kMiB;                 // protocol: L1 = 16 MiB
  p.cf.max_bytes_for_level_multiplier = 10;                  // protocol: x10 per level
  p.cf.level_compaction_dynamic_level_bytes = false;         // ADR-6: classic sizing, data in L0-L2
  p.cf.level0_file_num_compaction_trigger = 4;               // protocol: L0 trigger 4
  p.cf.compression = rocksdb::kNoCompression;                // D20: SST compression off
  p.cf.bottommost_compression = rocksdb::kNoCompression;     // D20: also on the last level
  p.cf.compression_per_level.clear();                        // D20: no per-level override

  rocksdb::BlockBasedTableOptions table;
  table.block_cache = rocksdb::NewLRUCache(64 * kMiB);       // protocol + ADR-6: one shared 64 MiB cache
  table.filter_policy.reset(rocksdb::NewBloomFilterPolicy(10));  // protocol: bloom 10 bits/key
  p.cf.table_factory.reset(rocksdb::NewBlockBasedTableFactory(table));  // same factory -> same cache

  // ---- writes ----
  p.ordinary.sync = false;                                   // protocol: ordinary writes not synced
  p.ordinary.disableWAL = false;                             // protocol: WAL enabled
  p.durable.sync = true;                                     // protocol: erasure state writes synced
  p.durable.disableWAL = false;
  return p;
}

std::vector<std::pair<std::string, std::string>> DescribePinnedOptions() {
  return {
      {"write_buffer_size", "4 MiB"},
      {"max_write_buffer_number", "2"},
      {"target_file_size_base", "4 MiB"},
      {"max_bytes_for_level_base", "16 MiB"},
      {"max_bytes_for_level_multiplier", "10"},
      {"level_compaction_dynamic_level_bytes", "false"},
      {"level0_file_num_compaction_trigger", "4"},
      {"compression", "none"},
      {"bottommost_compression", "none"},
      {"compression_per_level", "(empty)"},
      {"wal_compression", "none"},
      {"block_cache", "LRU 64 MiB, shared by all 4 column families"},
      {"filter_policy", "bloom, 10 bits per key"},
      {"max_background_jobs", "4"},
      {"use_direct_reads", "false"},
      {"use_direct_io_for_flush_and_compaction", "false"},
      {"rate_limiter", "none"},
      {"statistics", "enabled (CreateDBStatistics)"},
      {"WAL", "enabled; sync=false ordinary writes, sync=true erasure state writes"},
      {"column_families", "versions, subject_index, policy_state, audit_meta (+ unused default)"},
  };
}

Status FromRocks(const rocksdb::Status& s, const std::string& context) {
  if (s.ok()) return Status::Ok();
  return Status::Error(context + ": " + s.ToString());
}

Result<std::unique_ptr<Db>> Db::Open(const std::string& path, bool create_if_missing) {
  std::unique_ptr<Db> d(new Db());
  d->path_ = path;
  d->options_ = pinned_options(create_if_missing);

  std::vector<rocksdb::ColumnFamilyDescriptor> descs;
  descs.emplace_back(rocksdb::kDefaultColumnFamilyName, d->options_.cf);
  for (const char* name : kCfNames) descs.emplace_back(name, d->options_.cf);
  std::vector<rocksdb::ColumnFamilyHandle*> handles;
  rocksdb::Status s = rocksdb::DB::Open(d->options_.db, path, descs, &handles, &d->db_);
  if (!s.ok()) return FromRocks(s, "open " + path);
  d->default_cf_ = handles[0];
  for (int i = 0; i < 4; ++i) d->cf_[i] = handles[i + 1];
  return d;
}

Status Db::Close() {
  if (db_ == nullptr) return Status::Ok();
  Status result;
  for (auto*& h : cf_) {
    if (h != nullptr) {
      rocksdb::Status s = db_->DestroyColumnFamilyHandle(h);
      if (!s.ok() && result.ok()) result = FromRocks(s, "close column family");
      h = nullptr;
    }
  }
  if (default_cf_ != nullptr) {
    rocksdb::Status s = db_->DestroyColumnFamilyHandle(default_cf_);
    if (!s.ok() && result.ok()) result = FromRocks(s, "close default column family");
    default_cf_ = nullptr;
  }
  rocksdb::Status s = db_->Close();
  if (!s.ok() && result.ok()) result = FromRocks(s, "close " + path_);
  delete db_;
  db_ = nullptr;
  return result;
}

Db::~Db() { (void)Close(); }

std::map<std::string, std::uint64_t> Db::Statistics() const {
  std::map<std::string, std::uint64_t> out;
  if (options_.db.statistics) options_.db.statistics->getTickerMap(&out);
  return out;
}

}  // namespace forgetlsm
