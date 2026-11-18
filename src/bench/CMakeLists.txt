# Trace replayer library (src/bench/replayer.h): used by the tests (T15) and, from P6, fl_bench.
add_library(forgetlsm_replay STATIC replayer.cpp)
target_link_libraries(forgetlsm_replay PUBLIC forgetlsm_engine PRIVATE fl_warnings)

add_executable(fl_bench main.cpp)
target_link_libraries(fl_bench PRIVATE forgetlsm_engine fl_warnings)
