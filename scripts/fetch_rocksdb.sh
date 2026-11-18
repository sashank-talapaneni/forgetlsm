#!/usr/bin/env bash
# Fetch the pinned RocksDB release and build it as a static library.
# Usage: scripts/fetch_rocksdb.sh        (from the repo root or anywhere)
# Parallelism: FL_JOBS build jobs (default min(6, nproc); the laptop overheats at 22).
# Result: third_party/rocksdb/install/{include,lib} used by CMakeLists.txt.
# Re-running is a no-op once the build stamp matches the pinned commit and options.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
VERSIONS="$ROOT/third_party/VERSIONS"
get() { grep -E "^$1=" "$VERSIONS" | head -1 | cut -d= -f2-; }

TAG="$(get ROCKSDB_TAG)"
COMMIT="$(get ROCKSDB_COMMIT)"
REPO="$(get ROCKSDB_REPO)"
IFS=';' read -r -a OPTS <<< "$(get ROCKSDB_CMAKE_OPTIONS)"
[[ -n "$TAG" && -n "$COMMIT" && -n "$REPO" ]] || { echo "fetch_rocksdb: VERSIONS incomplete" >&2; exit 1; }

BASE="$ROOT/third_party/rocksdb"
SRC="$BASE/src"
BUILD="$BASE/build"
INSTALL="$BASE/install"
STAMP="$INSTALL/.forgetlsm-stamp"
WANT_STAMP="$COMMIT $(get ROCKSDB_CMAKE_OPTIONS)"

if [[ -f "$STAMP" && "$(cat "$STAMP")" == "$WANT_STAMP" && -f "$INSTALL/lib/librocksdb.a" ]]; then
  echo "fetch_rocksdb: RocksDB $TAG already built at $INSTALL"
  exit 0
fi

if [[ ! -d "$SRC/.git" ]]; then
  rm -rf "$SRC"
  echo "fetch_rocksdb: cloning $REPO at $TAG"
  git -c advice.detachedHead=false clone --quiet --depth 1 --branch "$TAG" "$REPO" "$SRC"
fi
HEAD="$(git -C "$SRC" rev-parse HEAD)"
if [[ "$HEAD" != "$COMMIT" ]]; then
  echo "fetch_rocksdb: $SRC is at $HEAD, expected $COMMIT ($TAG). Delete third_party/rocksdb and retry." >&2
  exit 1
fi

JOBS="${FL_JOBS:-$(( $(nproc) < 6 ? $(nproc) : 6 ))}"
[[ "$JOBS" =~ ^[1-9][0-9]*$ ]] || { echo "fetch_rocksdb: FL_JOBS must be a positive integer, got '$JOBS'" >&2; exit 1; }
GEN=()
command -v ninja >/dev/null 2>&1 && GEN=(-G Ninja)
rm -rf "$BUILD" "$INSTALL"
echo "fetch_rocksdb: building RocksDB $TAG with $JOBS jobs"
cmake -S "$SRC" -B "$BUILD" "${GEN[@]}" -DCMAKE_INSTALL_PREFIX="$INSTALL" "${OPTS[@]}" >"$BASE/configure.out" 2>&1 \
  || { tail -40 "$BASE/configure.out" >&2; exit 1; }
cmake --build "$BUILD" --parallel "$JOBS" --target rocksdb >"$BASE/build.out" 2>&1 \
  || { tail -40 "$BASE/build.out" >&2; exit 1; }
cmake --install "$BUILD" >"$BASE/install.out" 2>&1 \
  || { tail -40 "$BASE/install.out" >&2; exit 1; }
echo "$WANT_STAMP" > "$STAMP"
echo "fetch_rocksdb: done, installed to $INSTALL"
