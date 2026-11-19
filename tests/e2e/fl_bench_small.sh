#!/usr/bin/env bash
# Gate 3: fl_bench replays a small generated trace in A-D (P6b, Prompt 13).
# Usage: fl_bench_small.sh PATH_TO_fl_bench PATH_TO_gen_traces.py
set -uo pipefail
BENCH="$1"; GEN="$2"; fail=0
W="$(mktemp -d)"; trap 'rm -rf "$W"' EXIT
check() { if [[ "$2" == "$3" ]]; then echo "ok   $1"; else echo "FAIL $1: got [$2] want [$3]"; fail=1; fi; }
jget() { python3 -c 'import json,sys; d=json.load(open(sys.argv[1])); print(eval("d"+sys.argv[2]))' "$1" "$2"; }

python3 "$GEN" --preset small --seed 7 --out "$W/t.jsonl" 2>/dev/null || { echo "FAIL generator"; exit 1; }
python3 "$GEN" --preset small --seed 7 --out "$W/t2.jsonl" 2>/dev/null
cmp -s "$W/t.jsonl" "$W/t2.jsonl" && echo "ok   generator is deterministic" || { echo "FAIL generator determinism"; fail=1; }
lines=$(($(wc -l < "$W/t.jsonl") - 1))
sha=$(sha256sum "$W/t.jsonl" | cut -d' ' -f1)
for c in A B C D; do
  out="$W/run$c"
  "$BENCH" --trace "$W/t.jsonl" --config "$c" --out "$out" --threads 3 --tmax-s 3 > "$out.log" 2>&1; rc=$?
  check "$c exit" "$rc" "0"
  for f in latency.csv erasure_timeline.csv statistics.json summary.json manifest.json; do
    [[ -s "$out/$f" ]] || { echo "FAIL $c: $f missing"; fail=1; }
  done
  [[ -d "$out/work" ]] && { echo "FAIL $c: work directory left behind"; fail=1; }
  check "$c latency rows" "$(($(wc -l < "$out/latency.csv") - 1))" "$lines"
  check "$c timeline rows" "$(($(wc -l < "$out/erasure_timeline.csv") - 1))" "10"
  check "$c valid" "$(jget "$out/summary.json" '["valid"]')" "True"
  check "$c verify_log" "$(jget "$out/summary.json" '["verify_log"]' | cut -d' ' -f1)" "OK"
  check "$c manifest trace hash" "$(jget "$out/manifest.json" '["trace_sha256"]')" "$sha"
  check "$c manifest seed" "$(jget "$out/manifest.json" '["seed"]')" "7"
  check "$c manifest config" "$(jget "$out/manifest.json" '["config"]')" "$c"
  [[ "$(jget "$out/manifest.json" '["git_commit"]')" =~ ^[0-9a-f]{40}$ ]] || { echo "FAIL $c git_commit"; fail=1; }
  case $c in
    C|D) check "$c all COMPLETED" "$(jget "$out/summary.json" '["completed"]')" "10" ;;
    A|B) check "$c poller on" "$(jget "$out/manifest.json" '["filecheck_poll_ms"]')" "1000" ;;
  esac
done
# B and D remove keys: t_key_removed set; A and C: empty.
check "D t_key_removed" "$(awk -F, 'NR==2{print ($7!="")}' "$W/runD/erasure_timeline.csv")" "1"
check "C t_key_removed empty" "$(awk -F, 'NR==2{print ($7=="")}' "$W/runC/erasure_timeline.csv")" "1"
exit $fail
