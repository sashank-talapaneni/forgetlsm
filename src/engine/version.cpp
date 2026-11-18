#include "engine/version.h"

#ifndef FORGETLSM_VERSION
#error "FORGETLSM_VERSION must be defined by the build"
#endif

namespace forgetlsm {

const char* version() { return FORGETLSM_VERSION; }

}  // namespace forgetlsm
