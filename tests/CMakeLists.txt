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
  crash_test.cpp
  db_test.cpp
  audit_test.cpp
  cleanup_test.cpp
  erasure_keys_test.cpp
  erasure_test.cpp
  filecheck_test.cpp
  stats_test.cpp
  describe_test.cpp
  differential_test.cpp
  failpoint_test.cpp
  keys_test.cpp
  key_manager_test.cpp
  invariants_test.cpp
  json_test.cpp
  lock_manager_test.cpp
  model_test.cpp
  opgen_test.cpp
  policy_test.cpp
  policy_store_test.cpp
  replayer_test.cpp
  restart_floor_test.cpp
  status_test.cpp
  store_t3_test.cpp
  store_test.cpp
  value_codec_test.cpp
)
target_link_libraries(forgetlsm_tests PRIVATE forgetlsm_engine forgetlsm_replay GTest::gtest_main fl_warnings)
target_compile_definitions(forgetlsm_tests PRIVATE FL_CRASH_CHILD="$<TARGET_FILE:forgetlsm_crash_child>"
  FL_ERASURE_CRASH_CHILD="$<TARGET_FILE:forgetlsm_erasure_crash_child>"
  FL_TEST_DATA="${CMAKE_CURRENT_SOURCE_DIR}/data")
add_dependencies(forgetlsm_tests forgetlsm_crash_child forgetlsm_erasure_crash_child)
# T8 crash child (erasure steps): SIGKILLs itself at a named erasure failpoint.
add_executable(forgetlsm_erasure_crash_child erasure_crash_child.cpp)
target_link_libraries(forgetlsm_erasure_crash_child PRIVATE forgetlsm_engine fl_warnings)
# A deadlock shows up as a timeout instead of a hang.
gtest_discover_tests(forgetlsm_tests DISCOVERY_TIMEOUT 60 PROPERTIES TIMEOUT 600)

# Full T1 profile (seeds 1-60 x 10,000 ops; reduced from 1-100, docs/decisions.md ADR-7). Not part of `make test`: run `make t1-full`.
add_executable(forgetlsm_t1_full differential_test.cpp)
target_compile_definitions(forgetlsm_t1_full PRIVATE FL_T1_FULL=1)
target_link_libraries(forgetlsm_t1_full PRIVATE forgetlsm_engine GTest::gtest_main fl_warnings)
add_test(NAME t1_full COMMAND forgetlsm_t1_full --gtest_filter=Differential.FullT1Profile)
set_tests_properties(t1_full PROPERTIES LABELS t1_full TIMEOUT 14400)

# T4 crash test: the child process that is SIGKILLed, and the full profile (200 runs).
# Not part of `make test` (which runs the 20-run short profile): run `make t4-full`.
add_executable(forgetlsm_crash_child crash_child.cpp)
target_link_libraries(forgetlsm_crash_child PRIVATE forgetlsm_engine fl_warnings)
add_executable(forgetlsm_t4_full crash_test.cpp)
target_compile_definitions(forgetlsm_t4_full PRIVATE FL_T4_FULL=1
  FL_CRASH_CHILD="$<TARGET_FILE:forgetlsm_crash_child>")
target_link_libraries(forgetlsm_t4_full PRIVATE forgetlsm_engine GTest::gtest_main fl_warnings)
add_dependencies(forgetlsm_t4_full forgetlsm_crash_child)
add_test(NAME t4_full COMMAND forgetlsm_t4_full --gtest_filter=CrashT4.FullProfile)
set_tests_properties(t4_full PROPERTIES LABELS t4_full TIMEOUT 14400)

# CLI and bench smoke tests (black box, through the real binaries).
add_test(NAME cli_smoke
  COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/e2e/cli_smoke.sh"
          "$<TARGET_FILE:forgetlsm>" "$<TARGET_FILE:fl_bench>" "${PROJECT_VERSION}")

# Small driver for the trace replayer (fl_bench itself is phase P6).
add_executable(forgetlsm_replay_driver replay_driver.cpp)
target_link_libraries(forgetlsm_replay_driver PRIVATE forgetlsm_replay fl_warnings)

# Gate 3: fl_bench replays a small generated trace in A-D (P6b).
add_test(NAME fl_bench_small
  COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/e2e/fl_bench_small.sh"
          "$<TARGET_FILE:fl_bench>" "${CMAKE_SOURCE_DIR}/scripts/gen_traces.py")
set_tests_properties(fl_bench_small PROPERTIES TIMEOUT 300)

# P7a: the full CLI and the serve protocol (docs/protocol.md).
add_test(NAME cli_e2e COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/e2e/cli_e2e.sh" "$<TARGET_FILE:forgetlsm>")
set_tests_properties(cli_e2e PROPERTIES TIMEOUT 300)

# P7b: the ten-step demo against the locked tests/e2e/demo.expected (core freeze).
add_test(NAME demo COMMAND bash "${CMAKE_SOURCE_DIR}/scripts/demo_check.sh" --bin "$<TARGET_FILE:forgetlsm>")
set_tests_properties(demo PROPERTIES TIMEOUT 300)

# P7b: PostgreSQL results catalogue (skipped when the database is not reachable).
add_test(NAME catalogue COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/e2e/catalogue.sh" "$<TARGET_FILE:fl_bench>" "${CMAKE_SOURCE_DIR}")
set_tests_properties(catalogue PROPERTIES TIMEOUT 300 SKIP_RETURN_CODE 77)

# ADR-23 regression: 200 simultaneous erasures on a 10,000-subject dataset complete (C, D).
add_test(NAME cleanup_burst COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/e2e/cleanup_burst.sh" "$<TARGET_FILE:fl_bench>" "${CMAKE_SOURCE_DIR}")
set_tests_properties(cleanup_burst PROPERTIES TIMEOUT 600)

# P8a: bridge API tests (pytest in bridge/.venv); SKIP when the venv is absent.
add_test(NAME bridge COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/e2e/bridge.sh" "$<TARGET_FILE:forgetlsm>" "${CMAKE_SOURCE_DIR}")
set_tests_properties(bridge PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 600)

# P8b: console UI tests and production build; SKIP when ui/node_modules is absent.
add_test(NAME ui COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/e2e/ui.sh" "${CMAKE_SOURCE_DIR}")
set_tests_properties(ui PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 600)
