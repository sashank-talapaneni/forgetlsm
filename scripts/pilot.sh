#!/usr/bin/env bash
# Week 9 pilot (Evaluation section 3, ADR-23): configuration D at 1,000 / 10,000 / 100,000
# subjects with the default workload otherwise; one run each. Records the run time and the
# deepest LSM level with files. Thresholds: a run must take at most 30 minutes, and the
# default dataset (10,000 subjects) must span at least three levels (L0-L2).
#   scripts/pilot.sh [SIZES...]   (default: 1000 10000 100000)
#   PILOT_CONFIGS="A B C D" scripts/pilot.sh 1000    other configurations (default: D)
# Runs one at a time. Output: results/pilot/<config>_<subjects>/ (an existing directory is an error).
set -uo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
OUT="$ROOT/results/pilot"; mkdir -p "$OUT"
SIZES=("$@"); [[ ${#SIZES[@]} -gt 0 ]] || SIZES=(1000 10000 100000)
for n in "${SIZES[@]}"; do
  t="$OUT/trace_$n.jsonl"
  [[ -s "$t" ]] || nice -n 10 python3 "$ROOT/scripts/gen_traces.py" --subjects "$n" --seed 42 --out "$t"
  for c in ${PILOT_CONFIGS:-D}; do
    [[ -e "$OUT/${c}_$n" ]] && { echo "pilot: $OUT/${c}_$n exists; move it away first" >&2; continue; }
    s=$(date +%s)
    nice -n 10 "$ROOT/build/src/bench/fl_bench" --trace "$t" --config "$c" --out "$OUT/${c}_$n" --threads "${FL_JOBS:-3}"
    rc=$?
    echo "pilot $c subjects=$n exit=$rc wall_s=$(( $(date +%s) - s )) commit=$(git -C "$ROOT" rev-parse --short HEAD)" | tee -a "$OUT/pilot.log"
  done
done
