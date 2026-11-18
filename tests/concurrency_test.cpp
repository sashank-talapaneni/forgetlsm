// Concurrency of the store (spec section 9, D3, ADR-8).
//
// Several threads (max(2, FL_JOBS)) insert, correct and read at the same time, on
// different subjects, on one subject, on a few shared subjects, and as concurrent first
// inserts of one external ID. The simulated clock does not move during a run, so every
// commit gets T = previous + 1 (D3). After the threads finish:
//   - every operation succeeded, and the transaction times are exactly floor+1..floor+n;
//   - commit order (seen inside the commit mutex by an after_write failpoint callback,
//     with RocksDB's sequence number) has strictly increasing T;
//   - replaying the operations on the reference model in commit (T) order gives the same
//     result for every operation and the same whole state as the store;
//   - I1-I4 hold on the store (StoreInvariantChecker) and on the model.
// Reads during the run must see a consistent record (believed versions disjoint, I1).
#include <gtest/gtest.h>
#include <rocksdb/db.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <functional>
#include <map>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "engine/clock.h"
#include "engine/failpoint.h"
#include "engine/invariants.h"
#include "engine/keys.h"
#include "engine/model.h"
#include "engine/store.h"
#include "state_text.h"
#include "test_util.h"

namespace forgetlsm {
namespace {

using testing::ConcurrencyThreads;
using testing::StateText;
using testing::TempDir;

const Day kJan1 = DayFromCivil(2027, 1, 1);

// One acknowledged operation, as the thread that ran it saw it.
struct DoneOp {
  bool insert = false;
  std::string ext;
  std::uint64_t record_id = 0;  // correct only
  Day a = 0;                    // insert: valid_from
  Day e = kOpenValidEnd;        // correct only
  std::string payload;
  Day retention = 0;            // insert only
  std::uint8_t policy = 0;      // insert only
  std::vector<std::uint64_t> ids;
  TxTime t = 0;                 // from the returned ids
};

// Checks that a read result is internally consistent: sorted by version_id, and the
// believed versions (tx_end open) have pairwise disjoint valid intervals (I1 at now).
std::string CheckReadConsistent(const std::vector<Version>& vs) {
  for (std::size_t i = 1; i < vs.size(); ++i) {
    if (vs[i - 1].version_id >= vs[i].version_id) return "history not sorted by version_id";
  }
  std::vector<const Version*> open;
  for (const Version& v : vs) {
    if (v.tx_end == kOpenTxEnd) open.push_back(&v);
    if (!(v.tx_start < v.tx_end)) return "I3 violated in a read: " + FormatVersion(v);
  }
  std::sort(open.begin(), open.end(),
            [](const Version* x, const Version* y) { return x->valid_start < y->valid_start; });
  for (std::size_t i = 1; i < open.size(); ++i) {
    if (open[i - 1]->valid_end > open[i]->valid_start) {
      return "read saw overlapping believed versions: " + FormatVersion(*open[i - 1]) + " / " +
             FormatVersion(*open[i]);
    }
  }
  return "";
}

class ConcurrencyTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_TRUE(dir.ok());
    auto s = Store::Open(dir.sub("db"), true, clock, tx);
    ASSERT_TRUE(s.ok()) << s.status().ToString();
    store = std::move(s).value();
  }
  void TearDown() override { failpoint::DisarmAll(); }

  DoneOp Insert(const std::string& ext, Day from, const std::string& payload, Day retention,
                std::uint8_t policy, std::string* error) {
    DoneOp op;
    op.insert = true;
    op.ext = ext;
    op.a = from;
    op.payload = payload;
    op.retention = retention;
    op.policy = policy;
    auto r = store->insert_record(ext, from, payload, retention, policy);
    if (!r.ok()) {
      *error = "insert " + ext + ": " + r.status().ToString();
      return op;
    }
    op.ids = {r.value()};
    op.t = static_cast<TxTime>(r.value() >> 8);
    return op;
  }
  DoneOp Correct(const std::string& ext, std::uint64_t rid, Day a, Day e, const std::string& payload,
                 std::string* error) {
    DoneOp op;
    op.ext = ext;
    op.record_id = rid;
    op.a = a;
    op.e = e;
    op.payload = payload;
    auto r = store->correct(ext, rid, a, e, payload);
    if (!r.ok() || r.value().empty()) {
      *error = "correct " + ext + " " + std::to_string(rid) + ": " + r.status().ToString();
      return op;
    }
    op.ids = r.value();
    op.t = static_cast<TxTime>(r.value().front() >> 8);
    return op;
  }

  // Records (T, RocksDB sequence) in commit order, from inside the commit mutex.
  void WatchCommitOrder() {
#ifdef FL_FAILPOINTS
    auto fn = [this](std::int64_t t) {
      std::lock_guard<std::mutex> lock(order_mu);
      commit_order.emplace_back(t, store->db().raw()->GetLatestSequenceNumber());
    };
    failpoint::ArmCallback("insert.after_write", fn);
    failpoint::ArmCallback("correct.after_write", fn);
#endif
  }

  // Everything checked after a concurrent run (see the file comment).
  void Verify(std::vector<DoneOp> ops, TxTime floor) {
    ASSERT_FALSE(ops.empty());
    std::sort(ops.begin(), ops.end(), [](const DoneOp& x, const DoneOp& y) { return x.t < y.t; });
    // Frozen clock: T values are exactly floor+1 .. floor+n, one per commit (D3).
    const TxTime first = floor == kNoTxTime ? ops.front().t : floor + 1;
    for (std::size_t i = 0; i < ops.size(); ++i) {
      ASSERT_EQ(ops[i].t, first + static_cast<TxTime>(i)) << "transaction times not contiguous at " << i;
    }
    EXPECT_EQ(tx.last(), ops.back().t);
#ifdef FL_FAILPOINTS
    {
      std::lock_guard<std::mutex> lock(order_mu);
      // Only the concurrent part is watched; it is the tail of the sorted list.
      ASSERT_FALSE(commit_order.empty());
      for (std::size_t i = 1; i < commit_order.size(); ++i) {
        ASSERT_LT(commit_order[i - 1].first, commit_order[i].first)
            << "transaction times not increasing in commit order at commit " << i;
        ASSERT_LT(commit_order[i - 1].second, commit_order[i].second) << "RocksDB sequence at " << i;
      }
      const std::size_t off = ops.size() - commit_order.size();
      for (std::size_t i = 0; i < commit_order.size(); ++i) {
        ASSERT_EQ(commit_order[i].first, ops[off + i].t) << "commit " << i;
      }
    }
#endif
    // Sequential replay on the reference model in commit order.
    SimClock mclock(kJan1);
    TxTimeSource mtx(mclock, floor_at_open);
    ReferenceModel model(mclock, mtx);
    for (const DoneOp& op : ops) {
      std::vector<std::uint64_t> ids;
      if (op.insert) {
        auto r = model.insert_record(op.ext, op.a, op.payload, op.retention, op.policy);
        ASSERT_TRUE(r.ok()) << r.status().ToString();
        ids = {r.value()};
      } else {
        auto r = model.correct(op.ext, op.record_id, op.a, op.e, op.payload);
        ASSERT_TRUE(r.ok()) << r.status().ToString();
        ids = r.value();
      }
      ASSERT_EQ(ids, op.ids) << "replay differs at T=" << op.t;
    }
    const std::string store_text = StateText(*store);
    const std::string model_text = StateText(model);
    EXPECT_EQ(store_text, model_text);
    StoreInvariantChecker checker;
    Status s = checker.Check(*store);
    EXPECT_TRUE(s.ok()) << s.ToString();
    Status m = check_invariants(model);
    EXPECT_TRUE(m.ok()) << m.ToString();
  }

  // Runs `threads` workers for `ops_per_thread` operations each. `pick(thread, rng)`
  // chooses the subject index for each operation. Subjects get `initial_records`
  // records each before the threads start. Returns every acknowledged operation.
  std::vector<DoneOp> RunWorkload(const std::vector<std::string>& subjects, int initial_records,
                                  unsigned threads, int ops_per_thread, std::uint64_t seed,
                                  const std::function<std::size_t(unsigned, std::mt19937_64&)>& pick) {
    std::vector<DoneOp> all;
    std::string error;
    std::vector<std::vector<std::uint64_t>> records(subjects.size());
    for (std::size_t s = 0; s < subjects.size(); ++s) {
      for (int r = 0; r < initial_records; ++r) {
        DoneOp op = Insert(subjects[s], kJan1 + r * 7, "init-" + std::to_string(r), kJan1 + 180, 0, &error);
        EXPECT_TRUE(error.empty()) << error;
        records[s].push_back(op.ids.at(0));
        all.push_back(op);
      }
    }
    WatchCommitOrder();
    std::vector<std::vector<DoneOp>> per_thread(threads);
    std::vector<std::string> errors(threads);
    std::atomic<int> reads{0};
    std::atomic<bool> go{false};
    std::vector<std::thread> pool;
    for (unsigned th = 0; th < threads; ++th) {
      pool.emplace_back([&, th] {
        std::mt19937_64 rng(seed * 1000 + th);
        std::vector<std::vector<std::uint64_t>> mine(subjects.size());  // records this thread added
        while (!go.load()) std::this_thread::yield();
        for (int i = 0; i < ops_per_thread && errors[th].empty(); ++i) {
          const std::size_t s = pick(th, rng);
          const std::string& ext = subjects[s];
          const std::string payload = "t" + std::to_string(th) + "-" + std::to_string(i);
          const unsigned roll = static_cast<unsigned>(rng() % 100);
          const auto& shared = records[s];
          auto pick_record = [&]() -> std::uint64_t {
            const std::size_t n = shared.size() + mine[s].size();
            const std::size_t k = static_cast<std::size_t>(rng() % n);
            return k < shared.size() ? shared[k] : mine[s][k - shared.size()];
          };
          if (roll < 15) {  // read: must see a consistent record
            auto h = store->history(ext, pick_record());
            if (!h.ok()) {
              errors[th] = "history: " + h.status().ToString();
            } else {
              errors[th] = CheckReadConsistent(h.value());
            }
            ++reads;
          } else if (roll < 27) {  // insert a new record for this subject
            DoneOp op = Insert(ext, kJan1 + static_cast<Day>(rng() % 200), payload,
                               kJan1 + 180, static_cast<std::uint8_t>(rng() % 2), &errors[th]);
            if (errors[th].empty()) {
              mine[s].push_back(op.ids[0]);
              per_thread[th].push_back(std::move(op));
            }
          } else {  // correct: overlapping, nested, adjacent or open-ended ranges
            const Day a = kJan1 + static_cast<Day>(rng() % 200);
            const Day e = rng() % 4 == 0 ? kOpenValidEnd : a + 1 + static_cast<Day>(rng() % 60);
            DoneOp op = Correct(ext, pick_record(), a, e, payload, &errors[th]);
            if (errors[th].empty()) per_thread[th].push_back(std::move(op));
          }
        }
      });
    }
    go = true;
    for (auto& t : pool) t.join();
    failpoint::DisarmAll();
    for (unsigned th = 0; th < threads; ++th) {
      EXPECT_TRUE(errors[th].empty()) << "thread " << th << ": " << errors[th];
      for (auto& op : per_thread[th]) all.push_back(std::move(op));
    }
    EXPECT_GT(reads.load(), 0);
    return all;
  }

  TempDir dir{"conc"};
  SimClock clock{kJan1};
  TxTimeSource tx{clock};
  const TxTime floor_at_open = kNoTxTime;
  std::unique_ptr<Store> store;
  std::mutex order_mu;
  std::vector<std::pair<TxTime, std::uint64_t>> commit_order;
};

constexpr int kOpsPerThread = 1500;

TEST_F(ConcurrencyTest, DifferentSubjectsEqualSequentialReplayInCommitOrder) {
  const unsigned n = ConcurrencyThreads();
  std::vector<std::string> subjects;
  for (unsigned i = 0; i < n; ++i) subjects.push_back("D" + std::to_string(i));
  auto ops = RunWorkload(subjects, 2, n, kOpsPerThread, 1,
                         [](unsigned th, std::mt19937_64&) { return static_cast<std::size_t>(th); });
  Verify(std::move(ops), floor_at_open);
}

TEST_F(ConcurrencyTest, SameSubjectEqualsSequentialReplayInCommitOrder) {
  const unsigned n = ConcurrencyThreads();
  auto ops = RunWorkload({"SAME"}, 6, n, kOpsPerThread, 2,
                         [](unsigned, std::mt19937_64&) { return std::size_t{0}; });
  Verify(std::move(ops), floor_at_open);
}

TEST_F(ConcurrencyTest, FewSharedSubjectsEqualSequentialReplayInCommitOrder) {
  const unsigned n = ConcurrencyThreads();
  auto ops = RunWorkload({"M0", "M1", "M2"}, 3, n, kOpsPerThread, 3,
                         [](unsigned, std::mt19937_64& rng) { return static_cast<std::size_t>(rng() % 3); });
  Verify(std::move(ops), floor_at_open);
}

// Concurrent FIRST inserts of one external ID create exactly one subject (ADR-8 item 2).
TEST_F(ConcurrencyTest, ConcurrentFirstInsertsCreateExactlyOneSubject) {
  const unsigned n = ConcurrencyThreads();
  constexpr int kRounds = 40;
  WatchCommitOrder();
  std::vector<DoneOp> all;
  for (int round = 0; round < kRounds; ++round) {
    const std::string ext = "NEW" + std::to_string(round);
    std::vector<DoneOp> got(n);
    std::vector<std::string> errors(n);
    std::atomic<unsigned> ready{0};
    std::vector<std::thread> pool;
    for (unsigned th = 0; th < n; ++th) {
      pool.emplace_back([&, th] {
        ++ready;
        while (ready.load() < n) std::this_thread::yield();  // start together
        got[th] = Insert(ext, kJan1 + static_cast<Day>(th), "p" + std::to_string(th), kJan1 + 90, 1,
                         &errors[th]);
      });
    }
    for (auto& t : pool) t.join();
    for (unsigned th = 0; th < n; ++th) {
      ASSERT_TRUE(errors[th].empty()) << errors[th];
      all.push_back(got[th]);
    }
  }
  failpoint::DisarmAll();
  // Exactly one E and one S entry per external ID, each with n records.
  auto dump = store->DumpAll();
  ASSERT_TRUE(dump.ok()) << dump.status().ToString();
  ASSERT_EQ(dump.value().size(), static_cast<std::size_t>(kRounds));
  for (const auto& d : dump.value()) {
    EXPECT_EQ(d.s.record_count, n) << d.external_id;
    EXPECT_EQ(d.records.size(), n) << d.external_id;
  }
  int s_entries = 0, e_entries = 0;
  std::unique_ptr<rocksdb::Iterator> it(
      store->db().raw()->NewIterator(rocksdb::ReadOptions(), store->db().subject_index()));
  for (it->SeekToFirst(); it->Valid(); it->Next()) {
    if (it->key()[0] == keys::kSubjectPrefix) ++s_entries;
    if (it->key()[0] == keys::kExternalPrefix) ++e_entries;
  }
  EXPECT_EQ(s_entries, kRounds);
  EXPECT_EQ(e_entries, kRounds);
  Verify(std::move(all), floor_at_open);
}

}  // namespace
}  // namespace forgetlsm
