// Bitemporal version type shared by the reference model and the RocksDB store
// (spec sections 2 and 4, D2-D4).
#pragma once

#include <cstdint>
#include <string>

#include "engine/clock.h"

namespace forgetlsm {

constexpr int kMaxVersionsPerCommit = 255;  // ordinals 0..254 (spec section 2)

struct Version {
  std::uint64_t record_id = 0;
  std::uint64_t version_id = 0;
  Day valid_start = 0;
  Day valid_end = kOpenValidEnd;
  TxTime tx_start = 0;
  TxTime tx_end = kOpenTxEnd;
  std::string payload;

  friend bool operator==(const Version& a, const Version& b) {
    return a.record_id == b.record_id && a.version_id == b.version_id &&
           a.valid_start == b.valid_start && a.valid_end == b.valid_end &&
           a.tx_start == b.tx_start && a.tx_end == b.tx_end && a.payload == b.payload;
  }
  friend bool operator!=(const Version& a, const Version& b) { return !(a == b); }
};

// True when x matches the bitemporal query (v, k).
inline bool Matches(const Version& x, Day v, TxTime k) {
  return x.valid_start <= v && v < x.valid_end && x.tx_start <= k && k < x.tx_end;
}

constexpr std::uint64_t MakeVersionId(TxTime tx_start, int ordinal) {
  return (static_cast<std::uint64_t>(tx_start) << 8) | static_cast<std::uint64_t>(ordinal);
}

// "9.2 | valid 2027-01-01..open | tx 1798761600000000..open | id ..." for messages and tests.
std::string FormatVersion(const Version& v);

}  // namespace forgetlsm
