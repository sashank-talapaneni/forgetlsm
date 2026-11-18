// The operation generator is deterministic per seed and produces every shape.
#include "engine/opgen.h"

#include <gtest/gtest.h>

#include <map>
#include <set>
#include <string>
#include <vector>

namespace forgetlsm {
namespace {

std::vector<std::string> Sequence(std::uint64_t seed, int n, OpGenOptions options = {}) {
  OpGenerator gen(seed, options);
  std::vector<std::string> out;
  for (int i = 0; i < n; ++i) out.push_back(gen.next().ToString());
  return out;
}

TEST(OpGen, SameSeedSameSequence) {
  EXPECT_EQ(Sequence(7, 3000), Sequence(7, 3000));
  EXPECT_EQ(Sequence(1, 50), Sequence(1, 50));
}

TEST(OpGen, DifferentSeedsDiffer) { EXPECT_NE(Sequence(1, 200), Sequence(2, 200)); }

TEST(OpGen, FirstOpIsAnInsertAndSeqCountsUp) {
  OpGenerator gen(3);
  GenOp first = gen.next();
  EXPECT_EQ(first.kind, OpKind::kInsert);
  EXPECT_EQ(first.seq, 1u);
  for (std::uint64_t i = 2; i < 100; ++i) EXPECT_EQ(gen.next().seq, i);
}

TEST(OpGen, ProducesEveryShapeAndKind) {
  OpGenerator gen(11);
  std::map<OpShape, int> shapes;
  std::map<OpKind, int> kinds;
  for (int i = 0; i < 5000; ++i) {
    GenOp op = gen.next();
    ++shapes[op.shape];
    ++kinds[op.kind];
  }
  for (OpShape s : {OpShape::kNone, OpShape::kRandom, OpShape::kNested, OpShape::kAdjacent,
                    OpShape::kIdentical, OpShape::kOpenEnd, OpShape::kSpanning,
                    OpShape::kErrUnknownRecord, OpShape::kErrWrongSubject, OpShape::kErrInterval}) {
    EXPECT_GT(shapes[s], 0) << OpShapeName(s);
  }
  for (OpKind k : {OpKind::kInsert, OpKind::kCorrect, OpKind::kAdvanceClock}) EXPECT_GT(kinds[k], 0);
}

TEST(OpGen, OpsAreWellFormed) {
  OpGenOptions options;
  options.num_subjects = 4;
  OpGenerator gen(5, options);
  std::set<std::uint64_t> insert_seqs;
  for (int i = 0; i < 3000; ++i) {
    GenOp op = gen.next();
    if (op.kind == OpKind::kInsert) {
      insert_seqs.insert(op.seq);
      EXPECT_LT(op.valid_from, kOpenValidEnd);
      EXPECT_EQ(op.expected, Code::kOk);
    }
    if (op.kind == OpKind::kCorrect) {
      // Refs point to earlier inserts, except the deliberate unknown-record case (0).
      if (op.shape == OpShape::kErrUnknownRecord) {
        EXPECT_EQ(op.record_ref, 0u);
      } else {
        EXPECT_EQ(insert_seqs.count(op.record_ref), 1u) << op.ToString();
      }
      if (op.shape == OpShape::kErrInterval) {
        EXPECT_GE(op.valid_from, op.valid_to);
        EXPECT_EQ(op.expected, Code::kInvalidInterval);
      } else {
        EXPECT_LT(op.valid_from, op.valid_to) << op.ToString();
      }
    }
    if (op.kind == OpKind::kAdvanceClock) {
      EXPECT_GE(op.days, 1);
      EXPECT_LE(op.days, options.max_advance_days);
    }
    if (op.kind != OpKind::kAdvanceClock) {
      EXPECT_EQ(op.external_id.size(), 7u);
      EXPECT_EQ(op.external_id[0], 'S');
    }
  }
}

}  // namespace
}  // namespace forgetlsm
