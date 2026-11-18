include(FetchContent)
FetchContent_Declare(googletest
  URL "${FL_PIN_GTEST_URL}"
  URL_HASH "SHA256=${FL_PIN_GTEST_SHA256}"
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
set(BUILD_GMOCK OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(googletest)
include(GoogleTest)

add_executable(forgetlsm_tests
  clock_test.cpp
  concurrency_test.cpp
  db_test.cpp
  differential_test.cpp
  failpoint_test.cpp
  keys_test.cpp
  invariants_test.cpp
  lock_manager_test.cpp
  model_test.cpp
  opgen_test.cpp
  restart_floor_test.cpp
  status_test.cpp
  store_t3_test.cpp
  store_test.cpp
  value_codec_test.cpp
)
target_link_libraries(forgetlsm_tests PRIVATE forgetlsm_engine GTest::gtest_main fl_warnings)
# A deadlock shows up as a timeout instead of a hang.
gtest_discover_tests(forgetlsm_tests DISCOVERY_TIMEOUT 60 PROPERTIES TIMEOUT 600)

# Full T1 profile (seeds 1-60 x 10,000 ops; reduced from 1-100, docs/decisions.md ADR-7). Not part of `make test`: run `make t1-full`.
add_executable(forgetlsm_t1_full differential_test.cpp)
target_compile_definitions(forgetlsm_t1_full PRIVATE FL_T1_FULL=1)
target_link_libraries(forgetlsm_t1_full PRIVATE forgetlsm_engine GTest::gtest_main fl_warnings)
add_test(NAME t1_full COMMAND forgetlsm_t1_full --gtest_filter=Differential.FullT1Profile)
set_tests_properties(t1_full PROPERTIES LABELS t1_full TIMEOUT 14400)

# CLI and bench smoke tests (black box, through the real binaries).
add_test(NAME cli_smoke
  COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/e2e/cli_smoke.sh"
          "$<TARGET_FILE:forgetlsm>" "$<TARGET_FILE:fl_bench>" "${PROJECT_VERSION}")
