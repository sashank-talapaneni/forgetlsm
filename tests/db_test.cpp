// RocksDB wrapper: four column families, pinned options, reopen, statistics.
#include "engine/db.h"

#include <gtest/gtest.h>
#include <rocksdb/advanced_cache.h>
#include <rocksdb/db.h>
#include <rocksdb/filter_policy.h>
#include <rocksdb/options.h>
#include <rocksdb/table.h>

#include <algorithm>
#include <iostream>
#include <string>

#include "test_util.h"

namespace forgetlsm {
namespace {

using forgetlsm::testing::TempDir;

TEST(Db, CreatesFourColumnFamilies) {
  TempDir dir("db");
  ASSERT_TRUE(dir.ok());
  auto db = Db::Open(dir.sub("db"), /*create_if_missing=*/true);
  ASSERT_TRUE(db.ok()) << db.status().ToString();
  Db& d = *db.value();
  EXPECT_EQ(d.versions()->GetName(), "versions");
  EXPECT_EQ(d.subject_index()->GetName(), "subject_index");
  EXPECT_EQ(d.policy_state()->GetName(), "policy_state");
  EXPECT_EQ(d.audit_meta()->GetName(), "audit_meta");
  ASSERT_TRUE(d.Close().ok());

  std::vector<std::string> cfs;
  ASSERT_TRUE(rocksdb::DB::ListColumnFamilies(rocksdb::DBOptions(), dir.sub("db"), &cfs).ok());
  std::sort(cfs.begin(), cfs.end());
  EXPECT_EQ(cfs, (std::vector<std::string>{"audit_meta", "default", "policy_state", "subject_index",
                                           "versions"}));
}

TEST(Db, OpenMissingWithoutCreateFails) {
  TempDir dir("db");
  auto db = Db::Open(dir.sub("nope"), /*create_if_missing=*/false);
  EXPECT_FALSE(db.ok());
  EXPECT_EQ(db.status().code(), Code::kError);
  EXPECT_NE(db.status().message().find("nope"), std::string::npos) << db.status().ToString();
}

TEST(Db, ReopenKeepsData) {
  TempDir dir("db");
  {
    auto db = Db::Open(dir.sub("db"), true);
    ASSERT_TRUE(db.ok());
    ASSERT_TRUE(db.value()->raw()->Put(db.value()->ordinary_write(), db.value()->policy_state(), "k", "v").ok());
    ASSERT_TRUE(db.value()->Close().ok());
  }
  auto db = Db::Open(dir.sub("db"), /*create_if_missing=*/false);
  ASSERT_TRUE(db.ok()) << db.status().ToString();
  std::string v;
  ASSERT_TRUE(db.value()->raw()->Get(rocksdb::ReadOptions(), db.value()->policy_state(), "k", &v).ok());
  EXPECT_EQ(v, "v");
  // Destructor closes when Close() was not called.
}

TEST(Db, CloseTwiceIsHarmless) {
  TempDir dir("db");
  auto db = Db::Open(dir.sub("db"), true);
  ASSERT_TRUE(db.ok());
  EXPECT_TRUE(db.value()->Close().ok());
  EXPECT_TRUE(db.value()->Close().ok());
}

TEST(Db, PinnedOptionsAreAppliedToEveryColumnFamily) {
  TempDir dir("db");
  auto db = Db::Open(dir.sub("db"), true);
  ASSERT_TRUE(db.ok());
  Db& d = *db.value();
  for (auto* cf : {d.versions(), d.subject_index(), d.policy_state(), d.audit_meta()}) {
    rocksdb::Options o = d.raw()->GetOptions(cf);
    SCOPED_TRACE(cf->GetName());
    EXPECT_EQ(o.write_buffer_size, 4u << 20);
    EXPECT_EQ(o.max_write_buffer_number, 2);
    EXPECT_EQ(o.target_file_size_base, 4u << 20);
    EXPECT_EQ(o.max_bytes_for_level_base, 16u << 20);
    EXPECT_EQ(o.max_bytes_for_level_multiplier, 10.0);
    EXPECT_EQ(o.level0_file_num_compaction_trigger, 4);
    EXPECT_EQ(o.compression, rocksdb::kNoCompression);
    EXPECT_EQ(o.bottommost_compression, rocksdb::kNoCompression);
    EXPECT_TRUE(o.compression_per_level.empty());
    EXPECT_FALSE(o.level_compaction_dynamic_level_bytes);
    auto* bbt = o.table_factory->GetOptions<rocksdb::BlockBasedTableOptions>();
    ASSERT_NE(bbt, nullptr);
    ASSERT_NE(bbt->block_cache, nullptr);
    EXPECT_EQ(bbt->block_cache->GetCapacity(), 64u << 20);
    ASSERT_NE(bbt->filter_policy, nullptr);
    EXPECT_NE(std::string(bbt->filter_policy->CompatibilityName()).find("Bloom"), std::string::npos);
  }
  // One block cache shared by all four column families (ADR-6 item 2).
  auto cache_of = [&](rocksdb::ColumnFamilyHandle* cf) {
    return d.raw()->GetOptions(cf).table_factory->GetOptions<rocksdb::BlockBasedTableOptions>()->block_cache.get();
  };
  EXPECT_EQ(cache_of(d.versions()), cache_of(d.audit_meta()));
  EXPECT_EQ(cache_of(d.versions()), cache_of(d.policy_state()));
  EXPECT_EQ(cache_of(d.versions()), cache_of(d.subject_index()));

  rocksdb::DBOptions dbo = d.raw()->GetDBOptions();
  EXPECT_EQ(dbo.max_background_jobs, 4);
  EXPECT_EQ(dbo.wal_compression, rocksdb::kNoCompression);
  EXPECT_FALSE(dbo.use_direct_reads);
  EXPECT_FALSE(dbo.use_direct_io_for_flush_and_compaction);
  EXPECT_EQ(dbo.rate_limiter, nullptr);
  EXPECT_NE(dbo.statistics, nullptr);
  EXPECT_FALSE(d.ordinary_write().sync);
  EXPECT_FALSE(d.ordinary_write().disableWAL);
  EXPECT_TRUE(d.durable_write().sync);
  EXPECT_FALSE(d.durable_write().disableWAL);
}

TEST(Db, DescribesPinnedOptions) {
  auto lines = DescribePinnedOptions();
  ASSERT_GE(lines.size(), 15u);
  std::cout << "Pinned RocksDB options:\n";
  for (const auto& [name, value] : lines) std::cout << "  " << name << " = " << value << "\n";
  bool has_bloom = false;
  for (const auto& [name, value] : lines) has_bloom |= name == "filter_policy";
  EXPECT_TRUE(has_bloom);
}

TEST(Db, StatisticsAreExported) {
  TempDir dir("db");
  auto db = Db::Open(dir.sub("db"), true);
  ASSERT_TRUE(db.ok());
  Db& d = *db.value();
  for (int i = 0; i < 10; ++i) {
    ASSERT_TRUE(d.raw()->Put(d.ordinary_write(), d.versions(), "k" + std::to_string(i), "v").ok());
  }
  auto stats = d.Statistics();
  ASSERT_FALSE(stats.empty());
  ASSERT_EQ(stats.count("rocksdb.number.keys.written"), 1u);
  EXPECT_GE(stats.at("rocksdb.number.keys.written"), 10u);
}

}  // namespace
}  // namespace forgetlsm
