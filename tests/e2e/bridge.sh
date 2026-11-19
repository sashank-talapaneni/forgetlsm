#!/usr/bin/env bash
# Bridge API tests (P8a, ADR-24) against the built engine. Exits 77 (ctest SKIP) when
# bridge/.venv is missing, so a machine without the bridge's Python packages still passes.
# Usage: bridge.sh PATH_TO_forgetlsm SOURCE_DIR
set -uo pipefail
BIN="$1"; SRC="$2"; PY="$SRC/bridge/.venv/bin/python"
[[ -x "$PY" ]] || { echo "SKIP: bridge/.venv not found (see bridge/requirements.txt)"; exit 77; }
cd "$SRC/bridge" && FL_BIN="$BIN" "$PY" -m pytest tests -q -p no:cacheprovider
