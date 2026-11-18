// The strict JSON parser and canonical writer (engine/json.h, ADR-9 item 3).
#include "engine/json.h"

#include <gtest/gtest.h>

#include <string>

namespace forgetlsm::json {
namespace {

TEST(Json, ParsesEveryKind) {
  auto v = Parse(R"( {"a": [1, -2.5e3, true, false, null], "b": {"c": "x\"y\\z\n\u00e9\ud83d\ude00"}} )");
  ASSERT_TRUE(v.ok()) << v.status().ToString();
  const Value& a = *v.value().find("a");
  ASSERT_TRUE(a.is_array());
  EXPECT_EQ(a.as_array().size(), 5u);
  EXPECT_EQ(a.as_array()[0].as_int64().value(), 1);
  EXPECT_EQ(a.as_array()[1].number_lexeme(), "-2.5e3");
  EXPECT_FALSE(a.as_array()[1].as_int64().ok());
  EXPECT_TRUE(a.as_array()[2].as_bool());
  EXPECT_TRUE(a.as_array()[4].is_null());
  EXPECT_EQ(v.value().find("b")->find("c")->as_string(), "x\"y\\z\n\xc3\xa9\xf0\x9f\x98\x80");
  EXPECT_EQ(v.value().find("zz"), nullptr);
}

TEST(Json, CanonicalSortsKeysKeepsNumbersAndEscapes) {
  auto v = Parse(R"({"value": 9.20, "field": "cgpa", "n": {"z": 1, "a": [1,2]}, "t": "a\tb"})");
  ASSERT_TRUE(v.ok());
  EXPECT_EQ(Canonical(v.value()), R"({"field":"cgpa","n":{"a":[1,2],"z":1},"t":"a\tb","value":9.20})");
  auto round = Parse(Canonical(v.value()));
  ASSERT_TRUE(round.ok());
  EXPECT_EQ(Canonical(round.value()), Canonical(v.value()));
}

TEST(Json, Int64Range) {
  EXPECT_EQ(Parse("9223372036854775807").value().as_int64().value(), INT64_MAX);
  EXPECT_FALSE(Parse("9223372036854775808").value().as_int64().ok());
  EXPECT_EQ(Parse("-0").value().as_int64().value(), 0);
}

TEST(Json, RejectsMalformedInputWithAnOffset) {
  for (const char* bad : {"", "{", "{\"a\":1,}", "[1,]", "{\"a\" 1}", "01", "1.", "1e", "-", "+1",
                          "\"abc", "\"a\nb\"", "\"\\q\"", "\"\\u12\"", "\"\\ud800\"", "\"\\udc00\"",
                          "{\"a\":1,\"a\":2}", "{} x", "tru", "nul", "[1 2]", "{1:2}", "'a'"}) {
    auto r = Parse(bad);
    EXPECT_FALSE(r.ok()) << "accepted: " << bad;
    if (!r.ok()) {
      EXPECT_NE(r.status().message().find("json: offset"), std::string::npos) << bad;
    }
  }
}

TEST(Json, NestingLimit) {
  std::string deep(64, '['), close(64, ']');
  EXPECT_TRUE(Parse(deep + close).ok());
  EXPECT_FALSE(Parse("[" + deep + close + "]").ok());
}

}  // namespace
}  // namespace forgetlsm::json
