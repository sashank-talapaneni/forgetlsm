#!/usr/bin/env bash
# ADR-23 regression: 200 subjects erased at once on a 10,000-subject dataset (data in
# L0-L2); every request must reach COMPLETED in C and D. Before the fix, 2 of 200 did.
# Usage: cleanup_burst.sh PATH_TO_fl_bench SOURCE_DIR
set -uo pipefail
BENCH="$1"; SRC="$2"; fail=0
W="$(mktemp -d)"; trap 'rm -rf "$W"' EXIT
python3 "$SRC/scripts/gen_traces.py" --subjects 10000 --warmup 1000 --measure 2000 --erasure-frac 0.02 --seed 5 \
  --out "$W/t.jsonl" 2>/dev/null || { echo "FAIL generator"; exit 1; }
for c in C D; do
  "$BENCH" --trace "$W/t.jsonl" --config "$c" --out "$W/run$c" --threads 3 --tmax-s 120 || fail=1
  read -r req done esc < <(python3 -c '
import json, sys
s = json.load(open(sys.argv[1] + "/summary.json")); t = json.load(open(sys.argv[1] + "/statistics.json"))
print(s["requests"], s["completed"], t["cleanup"]["escalated_compactions"])' "$W/run$c")
  if [[ "$req" == 200 && "$done" == 200 ]]; then echo "ok   $c: 200/200 COMPLETED ($esc escalated compactions)"
  else echo "FAIL $c: $done/$req COMPLETED"; fail=1; fi
done
exit $fail
