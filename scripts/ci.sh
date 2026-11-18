#!/usr/bin/env bash
# ForgetLSM CI: fetch/build pinned RocksDB if absent, build with warnings as
# errors, run every test. Exits non-zero on any failure; prints PASS at the end.
# Usage: scripts/ci.sh            (BUILD_DIR=... to change the build directory)
# Parallelism: FL_JOBS jobs for make/ninja and ctest (default 3; the laptop overheats with more).
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"
BUILD_DIR="${BUILD_DIR:-build}"
FL_JOBS="${FL_JOBS:-3}"
[[ "$FL_JOBS" =~ ^[1-9][0-9]*$ ]] || { echo "ci.sh: FL_JOBS must be a positive integer, got '$FL_JOBS'" >&2; exit 1; }
export FL_JOBS
GEN="Unix Makefiles"
command -v ninja >/dev/null 2>&1 && GEN="Ninja"

echo "== ci.sh: environment"
echo "commit:   $(git rev-parse --short HEAD 2>/dev/null || echo unknown)"
echo "cmake:    $(cmake --version | head -1)"
echo "compiler: $(${CXX:-c++} --version | head -1)"
echo "openssl:  $(openssl version)"
echo "jobs:     $FL_JOBS (FL_JOBS)"
grep -E '^(ROCKSDB_TAG|OPENSSL_VERSION|GTEST_TAG)=' third_party/VERSIONS

echo "== ci.sh: RocksDB"
scripts/fetch_rocksdb.sh

echo "== ci.sh: configure ($GEN, -Wall -Wextra -Werror)"
cmake -S . -B "$BUILD_DIR" -G "$GEN" -DFL_WERROR=ON

echo "== ci.sh: build"
cmake --build "$BUILD_DIR" --parallel "$FL_JOBS"

echo "== ci.sh: test (all except the long t1_full and t4_full profiles; make t1-full, make t4-full)"
nice -n 10 ctest --test-dir "$BUILD_DIR" --output-on-failure -j "$FL_JOBS" -LE 't1_full|t4_full' 2>&1 | tee "$BUILD_DIR/ctest.out"
summary="$(grep -E 'tests passed' "$BUILD_DIR/ctest.out" | tail -1)"

echo "PASS: ci.sh — $summary"
