#include "engine/json.h"

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <limits>

namespace forgetlsm::json {

Value Value::Bool(bool b) {
  Value v;
  v.kind_ = Kind::kBool;
  v.bool_ = b;
  return v;
}
Value Value::Number(std::string lexeme) {
  Value v;
  v.kind_ = Kind::kNumber;
  v.text_ = std::move(lexeme);
  return v;
}
Value Value::String(std::string s) {
  Value v;
  v.kind_ = Kind::kString;
  v.text_ = std::move(s);
  return v;
}
Value Value::MakeArray(Array a) {
  Value v;
  v.kind_ = Kind::kArray;
  v.array_ = std::make_shared<const Array>(std::move(a));
  return v;
}
Value Value::MakeObject(Object o) {
  Value v;
  v.kind_ = Kind::kObject;
  v.object_ = std::make_shared<const Object>(std::move(o));
  return v;
}

Result<std::int64_t> Value::as_int64() const {
  if (kind_ != Kind::kNumber) return Status::Error("not a number");
  if (text_.find_first_of(".eE") != std::string::npos) return Status::Error("not an integer: " + text_);
  errno = 0;
  char* end = nullptr;
  long long v = std::strtoll(text_.c_str(), &end, 10);
  if (errno == ERANGE || end == nullptr || *end != '\0') return Status::Error("integer out of range: " + text_);
  return static_cast<std::int64_t>(v);
}

const Value* Value::find(const std::string& key) const {
  if (kind_ != Kind::kObject) return nullptr;
  auto it = object_->find(key);
  return it == object_->end() ? nullptr : &it->second;
}

namespace {

constexpr int kMaxDepth = 64;

class Parser {
 public:
  explicit Parser(std::string_view t) : t_(t) {}

  Result<Value> ParseDocument() {
    SkipWs();
    auto v = ParseValue(0);
    if (!v.ok()) return v;
    SkipWs();
    if (pos_ != t_.size()) return Fail("unexpected data after the value");
    return v;
  }

 private:
  Status Fail(const std::string& msg) const {
    return Status::Error("json: offset " + std::to_string(pos_) + ": " + msg);
  }
  bool AtEnd() const { return pos_ >= t_.size(); }
  char Peek() const { return t_[pos_]; }
  void SkipWs() {
    while (!AtEnd() && (Peek() == ' ' || Peek() == '\t' || Peek() == '\n' || Peek() == '\r')) ++pos_;
  }
  bool Literal(std::string_view word) {
    if (t_.substr(pos_, word.size()) != word) return false;
    pos_ += word.size();
    return true;
  }

  Result<Value> ParseValue(int depth) {
    if (depth >= kMaxDepth) return Fail("nesting deeper than 64");  // depth 0 = top level
    if (AtEnd()) return Fail("unexpected end of input");
    const char c = Peek();
    if (c == '{') return ParseObject(depth);
    if (c == '[') return ParseArray(depth);
    if (c == '"') {
      auto s = ParseString();
      if (!s.ok()) return s.status();
      return Value::String(std::move(s).value());
    }
    if (c == '-' || (c >= '0' && c <= '9')) return ParseNumber();
    if (Literal("true")) return Value::Bool(true);
    if (Literal("false")) return Value::Bool(false);
    if (Literal("null")) return Value::Null();
    return Fail(std::string("unexpected character '") + c + "'");
  }

  Result<Value> ParseObject(int depth) {
    ++pos_;  // {
    Value::Object obj;
    SkipWs();
    if (!AtEnd() && Peek() == '}') {
      ++pos_;
      return Value::MakeObject(std::move(obj));
    }
    while (true) {
      SkipWs();
      if (AtEnd() || Peek() != '"') return Fail("expected a string key");
      auto key = ParseString();
      if (!key.ok()) return key.status();
      SkipWs();
      if (AtEnd() || Peek() != ':') return Fail("expected ':'");
      ++pos_;
      SkipWs();
      auto v = ParseValue(depth + 1);
      if (!v.ok()) return v;
      if (!obj.emplace(key.value(), std::move(v).value()).second) {
        return Fail("duplicate key \"" + key.value() + "\"");
      }
      SkipWs();
      if (AtEnd()) return Fail("unexpected end of input in an object");
      if (Peek() == ',') {
        ++pos_;
        continue;
      }
      if (Peek() == '}') {
        ++pos_;
        return Value::MakeObject(std::move(obj));
      }
      return Fail("expected ',' or '}'");
    }
  }

  Result<Value> ParseArray(int depth) {
    ++pos_;  // [
    Value::Array arr;
    SkipWs();
    if (!AtEnd() && Peek() == ']') {
      ++pos_;
      return Value::MakeArray(std::move(arr));
    }
    while (true) {
      SkipWs();
      auto v = ParseValue(depth + 1);
      if (!v.ok()) return v;
      arr.push_back(std::move(v).value());
      SkipWs();
      if (AtEnd()) return Fail("unexpected end of input in an array");
      if (Peek() == ',') {
        ++pos_;
        continue;
      }
      if (Peek() == ']') {
        ++pos_;
        return Value::MakeArray(std::move(arr));
      }
      return Fail("expected ',' or ']'");
    }
  }

  Result<Value> ParseNumber() {
    const std::size_t start = pos_;
    if (Peek() == '-') ++pos_;
    if (AtEnd()) return Fail("bad number");
    if (Peek() == '0') {
      ++pos_;
      if (!AtEnd() && Peek() >= '0' && Peek() <= '9') return Fail("leading zero in a number");
    } else if (Peek() >= '1' && Peek() <= '9') {
      while (!AtEnd() && Peek() >= '0' && Peek() <= '9') ++pos_;
    } else {
      return Fail("bad number");
    }
    if (!AtEnd() && Peek() == '.') {
      ++pos_;
      if (AtEnd() || !(Peek() >= '0' && Peek() <= '9')) return Fail("digit expected after '.'");
      while (!AtEnd() && Peek() >= '0' && Peek() <= '9') ++pos_;
    }
    if (!AtEnd() && (Peek() == 'e' || Peek() == 'E')) {
      ++pos_;
      if (!AtEnd() && (Peek() == '+' || Peek() == '-')) ++pos_;
      if (AtEnd() || !(Peek() >= '0' && Peek() <= '9')) return Fail("digit expected in exponent");
      while (!AtEnd() && Peek() >= '0' && Peek() <= '9') ++pos_;
    }
    return Value::Number(std::string(t_.substr(start, pos_ - start)));
  }

  static void AppendUtf8(std::string& out, std::uint32_t cp) {
    if (cp < 0x80) {
      out += static_cast<char>(cp);
    } else if (cp < 0x800) {
      out += static_cast<char>(0xC0 | (cp >> 6));
      out += static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
      out += static_cast<char>(0xE0 | (cp >> 12));
      out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
      out += static_cast<char>(0x80 | (cp & 0x3F));
    } else {
      out += static_cast<char>(0xF0 | (cp >> 18));
      out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
      out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
      out += static_cast<char>(0x80 | (cp & 0x3F));
    }
  }

  Result<std::uint32_t> Hex4() {
    if (pos_ + 4 > t_.size()) return Fail("short \\u escape");
    std::uint32_t v = 0;
    for (int i = 0; i < 4; ++i) {
      const char c = t_[pos_++];
      v <<= 4;
      if (c >= '0' && c <= '9') v |= static_cast<std::uint32_t>(c - '0');
      else if (c >= 'a' && c <= 'f') v |= static_cast<std::uint32_t>(c - 'a' + 10);
      else if (c >= 'A' && c <= 'F') v |= static_cast<std::uint32_t>(c - 'A' + 10);
      else return Fail("bad hex digit in \\u escape");
    }
    return v;
  }

  Result<std::string> ParseString() {
    ++pos_;  // opening quote
    std::string out;
    while (true) {
      if (AtEnd()) return Fail("unterminated string");
      const unsigned char c = static_cast<unsigned char>(t_[pos_]);
      if (c == '"') {
        ++pos_;
        return out;
      }
      if (c < 0x20) return Fail("control character in a string");
      if (c != '\\') {
        out += static_cast<char>(c);
        ++pos_;
        continue;
      }
      ++pos_;
      if (AtEnd()) return Fail("unterminated escape");
      const char e = t_[pos_++];
      switch (e) {
        case '"': out += '"'; break;
        case '\\': out += '\\'; break;
        case '/': out += '/'; break;
        case 'b': out += '\b'; break;
        case 'f': out += '\f'; break;
        case 'n': out += '\n'; break;
        case 'r': out += '\r'; break;
        case 't': out += '\t'; break;
        case 'u': {
          auto hi = Hex4();
          if (!hi.ok()) return hi.status();
          std::uint32_t cp = hi.value();
          if (cp >= 0xDC00 && cp <= 0xDFFF) return Fail("lone low surrogate");
          if (cp >= 0xD800 && cp <= 0xDBFF) {
            if (t_.substr(pos_, 2) != "\\u") return Fail("lone high surrogate");
            pos_ += 2;
            auto lo = Hex4();
            if (!lo.ok()) return lo.status();
            if (lo.value() < 0xDC00 || lo.value() > 0xDFFF) return Fail("bad low surrogate");
            cp = 0x10000 + ((cp - 0xD800) << 10) + (lo.value() - 0xDC00);
          }
          AppendUtf8(out, cp);
          break;
        }
        default:
          return Fail(std::string("bad escape \\") + e);
      }
    }
  }

  std::string_view t_;
  std::size_t pos_ = 0;
};

void WriteString(std::string& out, const std::string& s) {
  out += '"';
  for (unsigned char c : s) {
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\b': out += "\\b"; break;
      case '\f': out += "\\f"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if (c < 0x20) {
          char buf[8];
          std::snprintf(buf, sizeof buf, "\\u%04x", c);
          out += buf;
        } else {
          out += static_cast<char>(c);
        }
    }
  }
  out += '"';
}

void Write(std::string& out, const Value& v) {
  switch (v.kind()) {
    case Value::Kind::kNull: out += "null"; break;
    case Value::Kind::kBool: out += v.as_bool() ? "true" : "false"; break;
    case Value::Kind::kNumber: out += v.number_lexeme(); break;
    case Value::Kind::kString: WriteString(out, v.as_string()); break;
    case Value::Kind::kArray: {
      out += '[';
      bool first = true;
      for (const Value& x : v.as_array()) {
        if (!first) out += ',';
        first = false;
        Write(out, x);
      }
      out += ']';
      break;
    }
    case Value::Kind::kObject: {
      out += '{';
      bool first = true;
      for (const auto& [k, x] : v.as_object()) {  // std::map: keys in bytewise order
        if (!first) out += ',';
        first = false;
        WriteString(out, k);
        out += ':';
        Write(out, x);
      }
      out += '}';
      break;
    }
  }
}

}  // namespace

Result<Value> Parse(std::string_view text) { return Parser(text).ParseDocument(); }

std::string Canonical(const Value& v) {
  std::string out;
  Write(out, v);
  return out;
}

}  // namespace forgetlsm::json
