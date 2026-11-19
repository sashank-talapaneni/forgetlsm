// File check (spec section 7, D15, D21, D22; ADR-14). Read-only, in-process.
//
// Preconditions: no open RocksDB snapshot older than the erasure's block commit (every
// engine read and iterator runs under a snapshot, so this also covers open iterators;
// ADR-17 item 1) and no checkpoint directory (any
// subdirectory of the database directory). SST scan: every live SST file whose key range
// overlaps a cleanup range is opened with SstFileReader and every raw entry (deletions
// too) in that range counts as a hit; a file with range deletions whose key range
// overlaps a cleanup range also counts as a hit (conservative: the public API does not
// expose range-deletion endpoints, ADR-14 item 3). WAL scan: the bytes of every live WAL
// file are searched for the 16-byte token and, if known, the external ID.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "engine/db.h"
#include "engine/keys.h"

namespace forgetlsm {

enum class FileCheckOutcome { kPass, kSnapshotOpen, kCheckpointPresent, kSstHits, kWalHits, kError };
const char* FileCheckOutcomeName(FileCheckOutcome o);  // PASS, SNAPSHOT_OPEN, ...

// One cleanup range: a column family index (0 versions, 1 subject_index, 2 policy_state,
// 3 audit_meta) and a half-open key range.
struct CleanupRange {
  int cf = 0;
  keys::KeyRange range;
};

// The ranges of one subject's cleanup job (spec section 7). compaction = true adds the
// whole E prefix when the external ID is unknown (D22); the file check never includes
// that prefix (other subjects' E keys live there), it covers token-keyed data only.
std::vector<CleanupRange> SubjectCleanupRanges(const keys::Token& token,
                                               const std::optional<std::string>& external_id, bool compaction);

struct FileCheckResult {
  FileCheckOutcome outcome = FileCheckOutcome::kError;
  std::uint64_t files_scanned = 0;    // SST + WAL files opened
  std::uint64_t entries_scanned = 0;  // SST entries read inside cleanup ranges
  std::uint64_t hits = 0;
  std::uint64_t hit_file = 0;         // file number of the first hit (SST or WAL)
  // SST_HITS from the conservative range-deletion rule (ADR-14 item 3): the hit file holds
  // range deletions and overlaps a cleanup range; its column family (ADR-23).
  bool range_deletion_hit = false;
  std::string hit_cf;
  std::int64_t duration_us = 0;       // steady_clock
  bool external_id_checked = false;
  std::string detail;                 // error text, or the hit location
  bool passed() const { return outcome == FileCheckOutcome::kPass; }
  std::string ToString() const;
};

// snapshot_floor (ADR-17 item 1): only a snapshot with a sequence number below it (opened
// before the erasure's block commit) fails the check with SNAPSHOT_OPEN; nullopt = any
// open snapshot does (inspect_files of a token without a known request).
FileCheckResult RunFileCheck(const Db& db, const keys::Token& token, const std::optional<std::string>& external_id,
                             std::optional<std::uint64_t> snapshot_floor = std::nullopt);

}  // namespace forgetlsm
