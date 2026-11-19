# Shared executor (CLI and serve, ADR-19).
add_library(forgetlsm_cli STATIC commands.cpp)
target_link_libraries(forgetlsm_cli PUBLIC forgetlsm_engine PRIVATE fl_warnings)

add_executable(forgetlsm main.cpp)
target_link_libraries(forgetlsm PRIVATE forgetlsm_cli forgetlsm_engine fl_warnings)
