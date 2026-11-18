// fl_bench: in-process trace replayer (spec section 10). Implemented in P6.
#include <iostream>

#include "engine/version.h"

int main(int, char**) {
  std::cerr << "fl_bench " << forgetlsm::version()
            << ": not implemented yet (phase P6). "
               "usage: fl_bench --trace FILE --config A|B|C|D --out DIR\n";
  return 2;
}
