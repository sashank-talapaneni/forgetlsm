#include "engine/status.h"
#include "engine/version.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <string>

using forgetlsm::Code;
using forgetlsm::Result;
using forgetlsm::Status;

TEST(Status, CodeNamesMatchSpecStrings) {
  EXPECT_STREQ(forgetlsm::CodeName(Code::kOk), "OK");
  EXPECT_STREQ(forgetlsm::CodeName(Code::kNotFound), "NOT_FOUND");
  EXPECT_STREQ(forgetlsm::CodeName(Code::kErased), "ERASED");
  EXPECT_STREQ(forgetlsm::CodeName(Code::kSubjectErasing), "SUBJECT_ERASING");
  EXPECT_STREQ(forgetlsm::CodeName(Code::kInvalidInterval), "INVALID_INTERVAL");
  EXPECT_STREQ(forgetlsm::CodeName(Code::kTooManyVersions), "TOO_MANY_VERSIONS");
  EXPECT_STREQ(forgetlsm::CodeName(Code::kNotCancellable), "NOT_CANCELLABLE");
  EXPECT_STREQ(forgetlsm::CodeName(Code::kError), "ERROR");
}

TEST(Status, FactoriesAndToString) {
  EXPECT_TRUE(Status::Ok().ok());
  EXPECT_EQ(Status::Ok().ToString(), "OK");
  EXPECT_EQ(Status::NotFound().code(), Code::kNotFound);
  EXPECT_EQ(Status::NotFound().ToString(), "NOT_FOUND");
  EXPECT_EQ(Status::Erased().code(), Code::kErased);
  EXPECT_EQ(Status::SubjectErasing().code(), Code::kSubjectErasing);
  EXPECT_EQ(Status::InvalidInterval("from >= to").ToString(), "INVALID_INTERVAL: from >= to");
  EXPECT_EQ(Status::TooManyVersions().code(), Code::kTooManyVersions);
  Status e = Status::Error("disk full");
  EXPECT_FALSE(e.ok());
  EXPECT_EQ(e.message(), "disk full");
  EXPECT_EQ(e.ToString(), "ERROR: disk full");
}

TEST(Result, HoldsValueOrStatus) {
  Result<int> a(42);
  ASSERT_TRUE(a.ok());
  EXPECT_EQ(a.value(), 42);
  Result<std::string> b(Status::Erased());
  EXPECT_FALSE(b.ok());
  EXPECT_EQ(b.status().code(), Code::kErased);
  Result<std::string> c(std::string("x"));
  EXPECT_EQ(std::move(c).value(), "x");
}

TEST(Version, IsNonEmptySemver) {
  std::string v = forgetlsm::version();
  EXPECT_FALSE(v.empty());
  EXPECT_EQ(std::count(v.begin(), v.end(), '.'), 2);
}
