// forgetlsm command-line interface (spec section 10). P0: --version and usage only.
#include <cstring>
#include <iostream>

#include "engine/version.h"

namespace {

const char kUsage[] =
    "usage: forgetlsm --db DIR --keys DIR --log DIR [--clock real|sim] [--encrypt on|off]\n"
    "                 [--cleanup background|prioritized] [--json] COMMAND [ARGS]\n"
    "       forgetlsm --version | --help\n"
    "\n"
    "commands:\n"
    "  insert                      insert a record (creates the subject if new)\n"
    "  correct                     correct a record over a valid-time range\n"
    "  read --mode current|valid|known|bitemporal|history\n"
    "  retention set               change a record's retention_until\n"
    "  hold place | hold release   place or release a SUBJECT/RECORD hold\n"
    "  erase request [--stop-after block] | resume | status | cancel\n"
    "  token-status                ERASED / ACTIVE / NOT_FOUND by token\n"
    "  verify-log                  check the audit hash chain and checkpoint\n"
    "  inspect-files               run the SST/WAL file check for a token\n"
    "  clock advance               move the simulated clock forward\n"
    "  serve                       JSON lines on stdin/stdout (docs/protocol.md)\n"
    "\n"
    "Only --version and --help are implemented so far (phase P0).\n";

}  // namespace

int main(int argc, char** argv) {
  if (argc == 2 && std::strcmp(argv[1], "--version") == 0) {
    std::cout << "forgetlsm " << forgetlsm::version() << "\n";
    return 0;
  }
  if (argc == 2 && (std::strcmp(argv[1], "--help") == 0 || std::strcmp(argv[1], "-h") == 0)) {
    std::cout << kUsage;
    return 0;
  }
  std::cerr << kUsage;
  return 2;
}
