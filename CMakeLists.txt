cmake_minimum_required(VERSION 3.22)
project(ForgetLSM VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

option(FL_WERROR "Treat warnings as errors in ForgetLSM code" ON)
option(FL_BUILD_TESTS "Build the GoogleTest suite" ON)

# ---- Pinned versions (third_party/VERSIONS) ---------------------------------
file(STRINGS "${CMAKE_SOURCE_DIR}/third_party/VERSIONS" _fl_versions REGEX "^[A-Z0-9_]+=")
foreach(_line IN LISTS _fl_versions)
  string(REGEX MATCH "^([A-Z0-9_]+)=(.*)$" _ "${_line}")
  set(FL_PIN_${CMAKE_MATCH_1} "${CMAKE_MATCH_2}")
endforeach()
string(REGEX REPLACE "^v" "" _rocksdb_version "${FL_PIN_ROCKSDB_TAG}")

# ---- RocksDB: only the build produced by scripts/fetch_rocksdb.sh -----------
set(FL_ROCKSDB_PREFIX "${CMAKE_SOURCE_DIR}/third_party/rocksdb/install")
if(NOT EXISTS "${FL_ROCKSDB_PREFIX}/lib/librocksdb.a")
  message(FATAL_ERROR "Pinned RocksDB not built. Run: scripts/fetch_rocksdb.sh")
endif()
find_package(Threads REQUIRED)
find_package(RocksDB ${_rocksdb_version} EXACT CONFIG REQUIRED
             PATHS "${FL_ROCKSDB_PREFIX}" NO_DEFAULT_PATH)
message(STATUS "RocksDB ${RocksDB_VERSION} from ${FL_ROCKSDB_PREFIX}")

# ---- OpenSSL: system 3.0 series, pinned version recorded --------------------
find_package(OpenSSL 3.0 REQUIRED)
if(NOT OPENSSL_VERSION MATCHES "^3\\.0\\.")
  message(FATAL_ERROR "OpenSSL 3.0.x required, found ${OPENSSL_VERSION}")
endif()
if(NOT OPENSSL_VERSION STREQUAL FL_PIN_OPENSSL_VERSION)
  message(WARNING "OpenSSL ${OPENSSL_VERSION} differs from pinned ${FL_PIN_OPENSSL_VERSION}; "
                  "measured runs must use the pinned version")
endif()
message(STATUS "OpenSSL ${OPENSSL_VERSION}")

# ---- Warnings for our own targets -------------------------------------------
add_library(fl_warnings INTERFACE)
target_compile_options(fl_warnings INTERFACE -Wall -Wextra $<$<BOOL:${FL_WERROR}>:-Werror>)

add_subdirectory(src/engine)
add_subdirectory(src/cli)
add_subdirectory(src/bench)

if(FL_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
