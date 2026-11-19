#!/usr/bin/env bash
# Runs scripts/demo.sh and compares its output with tests/e2e/demo.expected (P7b, ADR-20).
# Masked first: the random 128-bit subject token (32 hex characters, also the key file
# name) and every "timing ..." line (wall-clock latencies). Nothing else varies.
#   scripts/demo_check.sh [--bin PATH] [--write]   (--write regenerates demo.expected)
set -uo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
EXPECTED="$ROOT/tests/e2e/demo.expected"
ARGS=(); WRITE=0
while [[ $# -gt 0 ]]; do
  case "$1" in
    --bin) ARGS+=(--bin "$2"); shift 2 ;;
    --write) WRITE=1; shift ;;
    *) echo "usage: demo_check.sh [--bin PATH] [--write]" >&2; exit 2 ;;
  esac
done
mask() { sed -E 's/\b[0-9a-f]{32}\b/<TOKEN>/g; s/^timing .*/timing <masked>/'; }
start=$(date +%s)
out="$("$ROOT/scripts/demo.sh" "${ARGS[@]}" 2>&1)"; rc=$?
secs=$(( $(date +%s) - start ))
[[ $rc -eq 0 ]] || { echo "$out"; echo "FAIL: demo.sh exited $rc"; exit 1; }
masked="$(printf '%s\n' "$out" | mask)"
if [[ $WRITE -eq 1 ]]; then printf '%s\n' "$masked" > "$EXPECTED"; echo "wrote $EXPECTED"; exit 0; fi
if diff -u "$EXPECTED" <(printf '%s\n' "$masked"); then
  echo "PASS: demo output matches tests/e2e/demo.expected (${secs} s, limit 300 s)"
  [[ $secs -le 300 ]] || { echo "FAIL: demo took ${secs} s"; exit 1; }
else
  echo "FAIL: demo output differs from tests/e2e/demo.expected"; exit 1
fi
