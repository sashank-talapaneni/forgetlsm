// Statistics export (Evaluation sections 4-5, ADR-18): Store::StatisticsJson and the
// erasure milestones the benchmark driver turns into the erasure timeline CSV.
#include <filesystem>
#include <string>

#include <rocksdb/db.h>

#include "engine/json.h"
#include "engine/store.h"

namespace forgetlsm {
namespace {

json::Value Num(std::uint64_t v) { return json::Value::Number(std::to_string(v)); }
json::Value SNum(std::int64_t v) { return json::Value::Number(std::to_string(v)); }

// File type of a name in the DB directory, for the "file listing by type and size".
std::string FileType(const std::string& name) {
  auto ends = [&](const char* suf) {
    const std::string x(suf);
    return name.size() >= x.size() && name.compare(name.size() - x.size(), x.size(), x) == 0;
  };
  if (ends(".sst")) return "sst";
  if (ends(".log")) return "wal";
  if (name.rfind("MANIFEST-", 0) == 0) return "manifest";
  if (name.rfind("OPTIONS-", 0) == 0) return "options";
  if (name.rfind("LOG", 0) == 0) return "info_log";
  return "other";
}

}  // namespace

std::map<values::RequestState, std::int64_t> Store::erasure_milestones(std::int64_t request_id) const {
  std::lock_guard<std::mutex> g(er_->mu);
  auto it = er_->milestones.find(request_id);
  if (it == er_->milestones.end()) return {};
  return it->second;
}

std::string Store::StatisticsJson() const {
  json::Value::Object root;
  json::Value::Object tickers;
  for (const auto& [name, count] : db_->Statistics()) tickers[name] = Num(count);
  root["rocksdb_tickers"] = json::Value::MakeObject(std::move(tickers));

  rocksdb::DB* raw = db_->raw();
  json::Value::Object cfs;
  const std::pair<const char*, rocksdb::ColumnFamilyHandle*> handles[] = {
      {"versions", db_->versions()},
      {"subject_index", db_->subject_index()},
      {"policy_state", db_->policy_state()},
      {"audit_meta", db_->audit_meta()}};
  int deepest = -1;
  for (const auto& [name, h] : handles) {
    json::Value::Object cf;
    json::Value::Array levels;
    for (int l = 0; l < 7; ++l) {
      std::string v;
      std::uint64_t n = 0;
      if (raw->GetProperty(h, rocksdb::DB::Properties::kNumFilesAtLevelPrefix + std::to_string(l), &v)) {
        n = std::stoull(v);
      }
      if (n > 0 && l > deepest) deepest = l;
      levels.push_back(Num(n));
    }
    cf["files_per_level"] = json::Value::MakeArray(std::move(levels));
    for (const auto& [key, prop] : {std::pair<const char*, const std::string&>{"total_sst_bytes", rocksdb::DB::Properties::kTotalSstFilesSize},
                                    {"live_sst_bytes", rocksdb::DB::Properties::kLiveSstFilesSize},
                                    {"estimate_num_keys", rocksdb::DB::Properties::kEstimateNumKeys},
                                    {"num_deletes_active_mem", rocksdb::DB::Properties::kNumDeletesActiveMemTable}}) {
      std::uint64_t v = 0;
      (void)raw->GetIntProperty(h, prop, &v);
      cf[key] = Num(v);
    }
    cfs[name] = json::Value::MakeObject(std::move(cf));
  }
  root["column_families"] = json::Value::MakeObject(std::move(cfs));
  root["deepest_level_with_files"] = SNum(deepest);

  json::Value::Object files;
  std::error_code ec;
  for (const auto& e : std::filesystem::directory_iterator(db_->path(), ec)) {
    if (!e.is_regular_file(ec)) continue;
    const std::string type = FileType(e.path().filename().string());
    auto& slot = files[type];
    std::uint64_t count = 0, bytes = 0;
    if (slot.kind() == json::Value::Kind::kObject) {
      count = std::stoull(slot.as_object().at("count").number_lexeme());
      bytes = std::stoull(slot.as_object().at("bytes").number_lexeme());
    }
    slot = json::Value::MakeObject({{"count", Num(count + 1)}, {"bytes", Num(bytes + e.file_size(ec))}});
  }
  root["files_by_type"] = json::Value::MakeObject(std::move(files));

  const CleanupStats c = cleanup_stats();
  root["cleanup"] = json::Value::MakeObject({{"jobs_started", Num(c.jobs_started)},
                                             {"groups_started", Num(c.groups_started)},
                                             {"merged_groups", Num(c.merged_groups)},
                                             {"compact_range_calls", Num(c.compact_range_calls)},
                                             {"escalated_compactions", Num(c.escalated_compactions)},
                                             {"checks_passed", Num(c.checks_passed)},
                                             {"checks_failed", Num(c.checks_failed)},
                                             {"deadline_missed", Num(c.deadline_missed)},
                                             {"max_running", SNum(c.max_running)}});
  root["logical_bytes_written"] = Num(logical_bytes_written());
  root["audit_append_errors"] = Num(audit_errors_.load());
  return json::Canonical(json::Value::MakeObject(std::move(root)));
}

}  // namespace forgetlsm
