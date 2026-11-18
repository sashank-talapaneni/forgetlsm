// T3 on the RocksDB store: seeded random sequences with overlapping, nested, adjacent,
// identical, open-ended and spanning corrections (engine/opgen.h); I1-I4 are checked on
// what the store holds, read back from RocksDB, after EVERY operation
// (StoreInvariantChecker), and every result must be the one the generator expects.
// Seeds run in FL_JOBS threads (default 3), each with its own database.
#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "engine/clock.h"
#include "engine/invariants.h"
#include "engine/opgen.h"
#include "store_driver.h"
#include "test_util.h"

namespace forgetlsm {
namespace {

constexpr std::uint64_t kSeeds = 6;
constexpr int kOpsPerSeed = 1500;

struct SeedOutcome {
  std::string error;  // empty = passed
  std::map<OpShape, int> shapes;  // successful operations by shape
  std::size_t max_new_versions = 0;
  int checks = 0;
};

SeedOutcome RunSeed(std::uint64_t seed, const std::string& dir) {
  SeedOutcome out;
  SimClock clock(DayFromCivil(2027, 1, 1));
  TxTimeSource tx(clock);
  StoreDriver driver(clock, tx, dir);
  Status open = driver.Open(true);
  if (!open.ok()) {
    out.error = "open: " + open.ToString();
    return out;
  }
  // Some seeds use fewer subjects, so corrections pile up on fewer records.
  OpGenOptions options;
  options.num_subjects = seed % 2 == 0 ? 2 : 8;
  OpGenerator gen(seed, options);
  StoreInvariantChecker checker;
  for (int i = 0; i < kOpsPerSeed; ++i) {
    GenOp op = gen.next();
    OpOutcome r = driver.Apply(op);
    if (r.status.code() != op.expected) {
      out.error = "seed " + std::to_string(seed) + ": " + op.ToString() + " => " + r.ToString();
      return out;
    }
    if (r.status.ok()) {
      ++out.shapes[op.shape];
      if (op.kind == OpKind::kCorrect) out.max_new_versions = std::max(out.max_new_versions, r.ids.size());
    }
    Status inv = checker.Check(driver.store());
    ++out.checks;
    if (!inv.ok()) {
      out.error = "seed " + std::to_string(seed) + " after " + op.ToString() + ": " + inv.ToString();
      return out;
    }
  }
  return out;
}

TEST(StoreT3, InvariantsHoldAfterEveryOperation) {
  std::vector<SeedOutcome> results(kSeeds);
  std::atomic<std::uint64_t> next{1};
  const unsigned threads = std::min<unsigned>(testing::FlJobs(), kSeeds);
  std::vector<std::thread> pool;
  for (unsigned t = 0; t < threads; ++t) {
    pool.emplace_back([&] {
      for (std::uint64_t seed = next++; seed <= kSeeds; seed = next++) {
        testing::TempDir dir("t3-" + std::to_string(seed));
        results[seed - 1] = dir.ok() ? RunSeed(seed, dir.path()) : SeedOutcome{"no temp dir", {}, 0, 0};
      }
    });
  }
  for (auto& th : pool) th.join();

  std::map<OpShape, int> shapes;
  std::size_t max_new_versions = 0;
  int checks = 0;
  for (const SeedOutcome& r : results) {
    EXPECT_TRUE(r.error.empty()) << r.error;
    for (const auto& [s, n] : r.shapes) shapes[s] += n;
    max_new_versions = std::max(max_new_versions, r.max_new_versions);
    checks += r.checks;
  }
  for (OpShape s : {OpShape::kRandom, OpShape::kNested, OpShape::kAdjacent, OpShape::kIdentical,
                    OpShape::kOpenEnd, OpShape::kSpanning}) {
    EXPECT_GT(shapes[s], 0) << "shape never reached: " << OpShapeName(s);
  }
  EXPECT_EQ(max_new_versions, 3u);  // ADR-5 item 3: 3 is reached and never exceeded
  EXPECT_EQ(checks, static_cast<int>(kSeeds) * kOpsPerSeed);
  std::printf("T3 on the store: %llu seeds x %d ops, I1-I4 checked after every op (%d checks), %u threads;"
              " successful ops by shape:",
              static_cast<unsigned long long>(kSeeds), kOpsPerSeed, checks, threads);
  for (const auto& [s, n] : shapes) std::printf(" %s=%d", OpShapeName(s), n);
  std::printf("\n");
}

}  // namespace
}  // namespace forgetlsm
