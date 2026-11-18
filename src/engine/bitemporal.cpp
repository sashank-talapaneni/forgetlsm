#include "engine/bitemporal.h"

namespace forgetlsm {

namespace {
std::string FormatTx(TxTime t) { return t == kOpenTxEnd ? "open" : std::to_string(t); }
}  // namespace

std::string FormatVersion(const Version& v) {
  return v.payload + " | valid " + FormatDay(v.valid_start) + ".." + FormatDay(v.valid_end) +
         " | tx " + FormatTx(v.tx_start) + ".." + FormatTx(v.tx_end) + " | id " +
         std::to_string(v.version_id) + " rec " + std::to_string(v.record_id);
}

}  // namespace forgetlsm
