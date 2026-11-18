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
  db_test.cpp
  keys_test.cpp
  invariants_test.cpp
  model_test.cpp
  opgen_test.cpp
  status_test.cpp
  store_test.cpp
  value_codec_test.cpp
)
target_link_libraries(forgetlsm_tests PRIVATE forgetlsm_engine GTest::gtest_main fl_warnings)
gtest_discover_tests(forgetlsm_tests DISCOVERY_TIMEOUT 60)

# CLI and bench smoke tests (black box, through the real binaries).
add_test(NAME cli_smoke
  COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/e2e/cli_smoke.sh"
          "$<TARGET_FILE:forgetlsm>" "$<TARGET_FILE:fl_bench>" "${PROJECT_VERSION}")
