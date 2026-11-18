#!/usr/bin/env bash
# ForgetLSM CI: fetch/build pinned RocksDB if absent, build with warnings as
# errors, run every test. Exits non-zero on any failure; prints PASS at the end.
# Usage: scripts/ci.sh            (BUILD_DIR=... to change the build directory)
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"
BUILD_DIR="${BUILD_DIR:-build}"
GEN="Unix Makefiles"
command -v ninja >/dev/null 2>&1 && GEN="Ninja"

echo "== ci.sh: environment"
echo "commit:   $(git rev-parse --short HEAD 2>/dev/null || echo unknown)"
echo "cmake:    $(cmake --version | head -1)"
echo "compiler: $(${CXX:-c++} --version | head -1)"
echo "openssl:  $(openssl version)"
grep -E '^(ROCKSDB_TAG|OPENSSL_VERSION|GTEST_TAG)=' third_party/VERSIONS

echo "== ci.sh: RocksDB"
scripts/fetch_rocksdb.sh

echo "== ci.sh: configure ($GEN, -Wall -Wextra -Werror)"
cmake -S . -B "$BUILD_DIR" -G "$GEN" -DFL_WERROR=ON

echo "== ci.sh: build"
cmake --build "$BUILD_DIR" --parallel

echo "== ci.sh: test (all except the long t1_full profile; run it with make t1-full)"
ctest --test-dir "$BUILD_DIR" --output-on-failure -LE t1_full 2>&1 | tee "$BUILD_DIR/ctest.out"
summary="$(grep -E 'tests passed' "$BUILD_DIR/ctest.out" | tail -1)"

echo "PASS: ci.sh — $summary"
