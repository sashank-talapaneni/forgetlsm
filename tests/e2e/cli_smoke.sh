#!/usr/bin/env bash
# P0 smoke test of the forgetlsm and fl_bench binaries.
# Usage: cli_smoke.sh PATH_TO_forgetlsm PATH_TO_fl_bench EXPECTED_VERSION
set -uo pipefail
FL="$1"; BENCH="$2"; VER="$3"; fail=0
check() { if [[ "$2" == "$3" ]]; then echo "ok   $1"; else echo "FAIL $1: got [$2] want [$3]"; fail=1; fi; }

out="$("$FL" --version)"; rc=$?
check "forgetlsm --version output" "$out" "forgetlsm $VER"
check "forgetlsm --version exit"   "$rc"  "0"

out="$("$FL" --help)"; rc=$?
check "forgetlsm --help exit" "$rc" "0"
[[ "$out" == usage:* ]] && echo "ok   forgetlsm --help prints usage" || { echo "FAIL --help usage"; fail=1; }

err="$("$FL" 2>&1 >/dev/null)"; rc=$?
check "forgetlsm (no args) exit" "$rc" "2"
[[ "$err" == usage:* ]] && echo "ok   forgetlsm (no args) prints usage" || { echo "FAIL no-args usage"; fail=1; }

err="$("$BENCH" --trace x --config A --out y 2>&1)"; rc=$?
check "fl_bench exit" "$rc" "2"
[[ "$err" == *"cannot open trace x"* ]] && echo "ok   fl_bench names the missing trace" || { echo "FAIL fl_bench message: $err"; fail=1; }
exit $fail
