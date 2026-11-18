// A small strict JSON parser (RFC 8259) for trace lines and, later, serve mode (ADR-9 item 3).
//
// Strict: one value per text with only whitespace around it; no trailing commas, no
// comments, no leading zeros, no control characters inside strings, no duplicate object
// keys, \u escapes must form valid UTF-16 (surrogates paired), nesting at most 64 deep.
// Numbers keep their exact source text (lexeme), so re-serialising never changes them.
//
// Canonical() writes compact JSON with object keys sorted bytewise, no spaces, numbers
// as written, and strings escaped minimally (\" \\ and control characters as \n \t ...
// or \u00XX). It is the payload serialisation of ADR-9 item 4.
#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "engine/status.h"

namespace forgetlsm::json {

class Value {
 public:
  enum class Kind { kNull, kBool, kNumber, kString, kArray, kObject };
  using Array = std::vector<Value>;
  using Object = std::map<std::string, Value>;

  Value() = default;  // null
  static Value Null() { return Value(); }
  static Value Bool(bool b);
  static Value Number(std::string lexeme);  // lexeme must already be valid JSON
  static Value String(std::string s);
  static Value MakeArray(Array a);
  static Value MakeObject(Object o);

  Kind kind() const { return kind_; }
  bool is_null() const { return kind_ == Kind::kNull; }
  bool is_bool() const { return kind_ == Kind::kBool; }
  bool is_number() const { return kind_ == Kind::kNumber; }
  bool is_string() const { return kind_ == Kind::kString; }
  bool is_array() const { return kind_ == Kind::kArray; }
  bool is_object() const { return kind_ == Kind::kObject; }

  bool as_bool() const { return bool_; }
  const std::string& as_string() const { return text_; }      // string contents
  const std::string& number_lexeme() const { return text_; }  // number source text
  const Array& as_array() const { return *array_; }
  const Object& as_object() const { return *object_; }

  // The number as an integer: fails unless it is written as an integer (no fraction or
  // exponent) within the int64 range.
  Result<std::int64_t> as_int64() const;

  // Object member or nullptr (also nullptr when this is not an object).
  const Value* find(const std::string& key) const;

 private:
  Kind kind_ = Kind::kNull;
  bool bool_ = false;
  std::string text_;
  std::shared_ptr<const Array> array_;
  std::shared_ptr<const Object> object_;
};

// Parses exactly one JSON value. Errors name the byte offset: "json: offset 12: ...".
Result<Value> Parse(std::string_view text);

// Compact canonical serialisation (see the file comment).
std::string Canonical(const Value& v);

}  // namespace forgetlsm::json
