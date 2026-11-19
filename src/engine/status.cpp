#include "engine/status.h"

namespace forgetlsm {

const char* CodeName(Code code) {
  switch (code) {
    case Code::kOk: return "OK";
    case Code::kNotFound: return "NOT_FOUND";
    case Code::kErased: return "ERASED";
    case Code::kSubjectErasing: return "SUBJECT_ERASING";
    case Code::kInvalidInterval: return "INVALID_INTERVAL";
    case Code::kTooManyVersions: return "TOO_MANY_VERSIONS";
    case Code::kNotCancellable: return "NOT_CANCELLABLE";
    case Code::kError: return "ERROR";
  }
  return "ERROR";
}

std::string Status::ToString() const {
  std::string s = CodeName(code_);
  if (!ok() && !message_.empty()) s += ": " + message_;
  return s;
}

}  // namespace forgetlsm
