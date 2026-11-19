add_library(forgetlsm_engine STATIC
  aes_gcm_codec.cpp
  audit.cpp
  cleanup.cpp
  bitemporal.cpp
  clock.cpp
  db.cpp
  erasure.cpp
  filecheck.cpp
  keys.cpp
  invariants.cpp
  json.cpp
  key_manager.cpp
  failpoint.cpp
  lock_manager.cpp
  model.cpp
  opgen.cpp
  policy.cpp
  stats.cpp
  status.cpp
  store.cpp
  value_codec.cpp
  version.cpp
)
target_include_directories(forgetlsm_engine PUBLIC "${CMAKE_SOURCE_DIR}/src")
target_compile_definitions(forgetlsm_engine PRIVATE FORGETLSM_VERSION="${PROJECT_VERSION}")
target_link_libraries(forgetlsm_engine
  PUBLIC RocksDB::rocksdb OpenSSL::Crypto Threads::Threads
  PRIVATE fl_warnings)
if(FL_FAILPOINTS)
  target_compile_definitions(forgetlsm_engine PUBLIC FL_FAILPOINTS=1)
endif()
