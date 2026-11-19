#include "engine/filecheck.h"

#include <rocksdb/db.h>
#include <rocksdb/metadata.h>
#include <rocksdb/options.h>
#include <rocksdb/sst_file_reader.h>
#include <rocksdb/table_properties.h>
#include <rocksdb/transaction_log.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>

namespace forgetlsm {

const char* FileCheckOutcomeName(FileCheckOutcome o) {
  switch (o) {
    case FileCheckOutcome::kPass: return "PASS";
    case FileCheckOutcome::kSnapshotOpen: return "SNAPSHOT_OPEN";
    case FileCheckOutcome::kCheckpointPresent: return "CHECKPOINT_PRESENT";
    case FileCheckOutcome::kSstHits: return "SST_HITS";
    case FileCheckOutcome::kWalHits: return "WAL_HITS";
    case FileCheckOutcome::kError: return "ERROR";
  }
  return "?";
}

std::string FileCheckResult::ToString() const {
  std::string s = std::string(FileCheckOutcomeName(outcome)) + " files=" + std::to_string(files_scanned) +
                  " entries=" + std::to_string(entries_scanned) + " hits=" + std::to_string(hits);
  if (hits > 0) s += " file=" + std::to_string(hit_file);
  s += " external_id_checked=" + std::string(external_id_checked ? "true" : "false");
  if (!detail.empty()) s += " (" + detail + ")";
  return s;
}

std::vector<CleanupRange> SubjectCleanupRanges(const keys::Token& token,
                                               const std::optional<std::string>& external_id, bool compaction) {
  std::vector<CleanupRange> out = {{0, keys::VersionRange(token)},
                                   {1, keys::SubjectVersionRange(token)},
                                   {1, keys::SubjectRange(token)},
                                   {2, keys::RetentionRange(token)},
                                   {2, keys::HoldRange(token)}};
  if (external_id) {
    auto e = keys::Encode(keys::ExternalKey{*external_id});
    if (e.ok()) out.push_back({1, {e.value(), e.value() + std::string(1, '\0')}});
  } else if (compaction) {
    out.push_back({1, keys::AllExternalRange()});
  }
  return out;
}

namespace {

int CfIndex(const std::string& name) {
  if (name == "versions") return 0;
  if (name == "subject_index") return 1;
  if (name == "policy_state") return 2;
  if (name == "audit_meta") return 3;
  return -1;
}

// [a_lo, a_hi] (inclusive SST bounds) overlaps [b.start, b.end).
bool Overlaps(const std::string& lo, const std::string& hi, const keys::KeyRange& r) {
  return lo < r.end && hi >= r.start;
}

bool Contains(const std::string& hay, const std::string& needle) {
  return !needle.empty() && std::search(hay.begin(), hay.end(), needle.begin(), needle.end()) != hay.end();
}

}  // namespace

FileCheckResult RunFileCheck(const Db& db, const keys::Token& token, const std::optional<std::string>& external_id,
                             std::optional<std::uint64_t> snapshot_floor) {
  const auto t0 = std::chrono::steady_clock::now();
  FileCheckResult r;
  r.external_id_checked = external_id.has_value();
  auto done = [&](FileCheckOutcome o) {
    r.outcome = o;
    r.duration_us =
        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count();
    return r;
  };
  rocksdb::DB* raw = db.raw();
  // Preconditions.
  std::uint64_t snapshots = 0;
  if (!raw->GetIntProperty(rocksdb::DB::Properties::kNumSnapshots, &snapshots)) {
    r.detail = "num-snapshots property unavailable";
    return done(FileCheckOutcome::kError);
  }
  // A snapshot opened after the block commit cannot see the subject's data as readable
  // and does not hold up completion (ADR-17 item 1). Unknown oldest: be strict. Snapshots
  // come and go while we read: if the count says some are open but the oldest reads 0
  // (the last one was released in between), count again, a few times (ADR-23 item 2).
  for (int tries = 0; snapshots > 0; ++tries) {
    std::uint64_t oldest = 0;
    const bool have_oldest = raw->GetIntProperty(rocksdb::DB::Properties::kOldestSnapshotSequence, &oldest);
    if (have_oldest && oldest == 0 && tries < 3 &&
        raw->GetIntProperty(rocksdb::DB::Properties::kNumSnapshots, &snapshots)) {
      continue;  // loop ends when the new count is 0
    }
    if (!snapshot_floor || !have_oldest || oldest < *snapshot_floor) {
      r.detail = std::to_string(snapshots) + " snapshot(s) open, oldest seq " + std::to_string(oldest);
      return done(FileCheckOutcome::kSnapshotOpen);
    }
    break;
  }
  std::error_code ec;
  for (const auto& e : std::filesystem::directory_iterator(db.path(), ec)) {
    if (e.is_directory()) {
      r.detail = "directory " + e.path().filename().string();
      return done(FileCheckOutcome::kCheckpointPresent);
    }
  }
  if (ec) {
    r.detail = "cannot list " + db.path() + ": " + ec.message();
    return done(FileCheckOutcome::kError);
  }
  const std::vector<CleanupRange> ranges = SubjectCleanupRanges(token, external_id, false);

  // SST scan.
  std::vector<rocksdb::LiveFileMetaData> files;
  raw->GetLiveFilesMetaData(&files);
  std::sort(files.begin(), files.end(), [](const auto& a, const auto& b) { return a.file_number < b.file_number; });
  for (const rocksdb::LiveFileMetaData& f : files) {
    const int cf = CfIndex(f.column_family_name);
    std::vector<const keys::KeyRange*> mine;
    for (const CleanupRange& c : ranges) {
      if (c.cf == cf && Overlaps(f.smallestkey, f.largestkey, c.range)) mine.push_back(&c.range);
    }
    if (mine.empty()) continue;
    rocksdb::Options opts;
    rocksdb::SstFileReader reader(opts);
    const std::string path = f.directory + "/" + f.relative_filename;
    rocksdb::Status s = reader.Open(path);
    if (!s.ok()) {
      r.detail = "open " + path + ": " + s.ToString();  // e.g. removed by a compaction meanwhile
      return done(FileCheckOutcome::kError);
    }
    ++r.files_scanned;
    auto props = reader.GetTableProperties();
    if (props && props->num_range_deletions > 0) {
      ++r.hits;
      r.hit_file = f.file_number;
      r.detail = "range deletion in " + f.relative_filename;
      r.range_deletion_hit = true;
      r.hit_cf = f.column_family_name;
      return done(FileCheckOutcome::kSstHits);
    }
    std::unique_ptr<rocksdb::Iterator> it = reader.NewTableIterator();
    if (!it) {
      r.detail = "no table iterator for " + path;
      return done(FileCheckOutcome::kError);
    }
    for (const keys::KeyRange* range : mine) {
      for (it->Seek(rocksdb::Slice(range->start)); it->Valid(); it->Next()) {
        // Internal key = user key + 8 bytes (sequence number and type).
        const rocksdb::Slice ik = it->key();
        if (ik.size() < 8) continue;
        const std::string user(ik.data(), ik.size() - 8);
        if (user >= range->end) break;
        if (user < range->start) continue;
        ++r.entries_scanned;
        ++r.hits;
      }
      if (!it->status().ok()) {
        r.detail = "scan " + path + ": " + it->status().ToString();
        return done(FileCheckOutcome::kError);
      }
      if (r.hits > 0) {
        r.hit_file = f.file_number;
        r.detail = "entries in " + f.relative_filename;
        return done(FileCheckOutcome::kSstHits);
      }
    }
  }

  // WAL scan.
  rocksdb::VectorWalPtr wals;
  rocksdb::Status s = raw->GetSortedWalFiles(wals);
  if (!s.ok()) {
    r.detail = "list WAL files: " + s.ToString();
    return done(FileCheckOutcome::kError);
  }
  const std::string tok(reinterpret_cast<const char*>(token.data()), token.size());
  const std::string wal_dir = raw->GetOptions().wal_dir.empty() ? db.path() : raw->GetOptions().wal_dir;
  for (const auto& w : wals) {
    const std::string path =
        (w->Type() == rocksdb::kArchivedLogFile ? wal_dir + "/archive" : wal_dir) + "/" +
        std::filesystem::path(w->PathName()).filename().string();
    std::ifstream in(path, std::ios::binary);
    if (!in) continue;  // removed after the listing: obsolete, nothing left to check
    const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    ++r.files_scanned;
    if (Contains(bytes, tok) || (external_id && Contains(bytes, *external_id))) {
      ++r.hits;
      r.hit_file = w->LogNumber();
      r.detail = "WAL " + std::filesystem::path(path).filename().string();
      return done(FileCheckOutcome::kWalHits);
    }
  }
  return done(FileCheckOutcome::kPass);
}

}  // namespace forgetlsm
