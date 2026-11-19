// Result codes shared by every engine operation (spec sections 3, 6, 7, 8).
// Later phases add codes here; the names printed by CodeName are the
// strings the CLI and serve protocol use.
#pragma once

#include <cassert>
#include <optional>
#include <string>
#include <utility>

namespace forgetlsm {

enum class Code {
  kOk,
  kNotFound,
  kErased,
  kSubjectErasing,
  kInvalidInterval,
  kTooManyVersions,
  kNotCancellable,  // cancel_erasure on a request that is not POSTPONED (spec 3, ADR-11)
  kError,  // generic error; details are in the message
};

// "OK", "NOT_FOUND", "ERASED", "SUBJECT_ERASING", "INVALID_INTERVAL",
// "TOO_MANY_VERSIONS", "NOT_CANCELLABLE", "ERROR".
const char* CodeName(Code code);

class Status {
 public:
  Status() = default;  // OK
  Status(Code code, std::string message) : code_(code), message_(std::move(message)) {}

  static Status Ok() { return Status(); }
  static Status NotFound(std::string msg = {}) { return {Code::kNotFound, std::move(msg)}; }
  static Status Erased(std::string msg = {}) { return {Code::kErased, std::move(msg)}; }
  static Status SubjectErasing(std::string msg = {}) {
    return {Code::kSubjectErasing, std::move(msg)};
  }
  static Status InvalidInterval(std::string msg = {}) {
    return {Code::kInvalidInterval, std::move(msg)};
  }
  static Status TooManyVersions(std::string msg = {}) {
    return {Code::kTooManyVersions, std::move(msg)};
  }
  static Status NotCancellable(std::string msg = {}) {
    return {Code::kNotCancellable, std::move(msg)};
  }
  static Status Error(std::string msg) { return {Code::kError, std::move(msg)}; }

  bool ok() const { return code_ == Code::kOk; }
  Code code() const { return code_; }
  const std::string& message() const { return message_; }
  // "OK", or "<CODE>" / "<CODE>: <message>".
  std::string ToString() const;

  friend bool operator==(const Status& a, const Status& b) {
    return a.code_ == b.code_ && a.message_ == b.message_;
  }

 private:
  Code code_ = Code::kOk;
  std::string message_;
};

// Either a value (status OK) or a non-OK Status.
template <typename T>
class Result {
 public:
  Result(T value) : value_(std::move(value)) {}  // NOLINT: implicit by design
  Result(Status status) : status_(std::move(status)) {  // NOLINT
    assert(!status_.ok() && "Result built from an OK Status needs a value");
    if (status_.ok()) status_ = Status::Error("Result built from OK status without a value");
  }

  bool ok() const { return status_.ok(); }
  const Status& status() const { return status_; }
  const T& value() const& {
    assert(ok());
    return *value_;
  }
  // By value (moved out), so `for (auto& x : f().value())` over a temporary is safe.
  T value() && {
    assert(ok());
    return std::move(*value_);
  }

 private:
  Status status_;
  std::optional<T> value_;
};

}  // namespace forgetlsm
