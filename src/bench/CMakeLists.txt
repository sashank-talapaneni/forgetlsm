# Trace replayer library (src/bench/replayer.h): used by the tests (T15) and fl_bench.
add_library(forgetlsm_replay STATIC replayer.cpp)
target_link_libraries(forgetlsm_replay PUBLIC forgetlsm_engine PRIVATE fl_warnings)

add_executable(fl_bench main.cpp)
target_link_libraries(fl_bench PRIVATE forgetlsm_replay forgetlsm_engine fl_warnings)
# Environment manifest fields (Evaluation section 4).
string(TOUPPER "${CMAKE_BUILD_TYPE}" FL_BT_UPPER)
target_compile_definitions(fl_bench PRIVATE
  FL_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
  FL_BUILD_TYPE="${CMAKE_BUILD_TYPE}"
  FL_CXX_FLAGS="${CMAKE_CXX_FLAGS} ${CMAKE_CXX_FLAGS_${FL_BT_UPPER}}")
