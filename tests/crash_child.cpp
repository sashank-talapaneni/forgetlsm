// Child process for the T4 crash test (tests/crash_test.cpp). Not a test by itself.
//
//   forgetlsm_crash_child DB_DIR ACK_FILE SEED OPS [FAILPOINT HIT]
//
// Opens (creates) the store at DB_DIR with a simulated clock at 2027-01-01, then applies
// OPS operations from OpGenerator(SEED, CrashOpOptions()) one at a time. Before the first
// operation it appends "0\n" to ACK_FILE; after operation i returns it appends "i\n"
// (one write(2) each, no buffering, so a SIGKILL loses nothing already acknowledged).
// With FAILPOINT and HIT, the HIT-th hit of that failpoint kills the process with SIGKILL
// (otherwise the parent kills it on a timer). Exits 0 after the last operation.
#include <fcntl.h>
#include <signal.h>
#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <string>

#include "crash_ops.h"
#include "engine/clock.h"
#include "engine/failpoint.h"
#include "engine/opgen.h"
#include "store_driver.h"

namespace {

int ack_fd = -1;

void Ack(long i) {
  char buf[32];
  int n = std::snprintf(buf, sizeof buf, "%ld\n", i);
  if (::write(ack_fd, buf, static_cast<std::size_t>(n)) != n) std::_Exit(3);
}

}  // namespace

int main(int argc, char** argv) {
  using namespace forgetlsm;
  if (argc != 5 && argc != 7) {
    std::fprintf(stderr, "usage: %s DB_DIR ACK_FILE SEED OPS [FAILPOINT HIT]\n", argv[0]);
    return 2;
  }
  const std::string db = argv[1];
  ack_fd = ::open(argv[2], O_WRONLY | O_CREAT | O_APPEND, 0644);
  if (ack_fd < 0) return 2;
  const std::uint64_t seed = std::strtoull(argv[3], nullptr, 10);
  const long ops = std::strtol(argv[4], nullptr, 10);

  if (argc == 7) {
#ifdef FL_FAILPOINTS
    static std::atomic<long> hits{0};
    static long kill_at = 0;
    kill_at = std::strtol(argv[6], nullptr, 10);
    failpoint::ArmCallback(argv[5], [](std::int64_t) {
      if (++hits == kill_at) ::raise(SIGKILL);
    });
#else
    std::fprintf(stderr, "crash_child: failpoints are compiled out (FL_FAILPOINTS=OFF)\n");
    return 2;
#endif
  }

  SimClock clock(testing::kCrashStartDay);
  TxTimeSource tx(clock);
  StoreDriver driver(clock, tx, db);
  Status open = driver.Open(true);
  if (!open.ok()) {
    std::fprintf(stderr, "crash_child: open: %s\n", open.ToString().c_str());
    return 4;
  }
  OpGenerator gen(seed, testing::CrashOpOptions());
  Ack(0);
  for (long i = 1; i <= ops; ++i) {
    GenOp op = gen.next();
    OpOutcome out = driver.Apply(op);
    if (out.status.code() != op.expected) {
      std::fprintf(stderr, "crash_child: op %ld %s => %s\n", i, op.ToString().c_str(),
                   out.ToString().c_str());
      return 5;
    }
    Ack(i);
  }
  return 0;
}
