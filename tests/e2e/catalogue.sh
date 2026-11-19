#!/usr/bin/env bash
# P7b: the PostgreSQL results catalogue (C13, ADR-22). Loads small fl_bench runs (B, D)
# into a throwaway schema of database forgetlsm, checks the six tables, drops the schema.
# Exits 77 (ctest SKIP) when psql cannot reach the database.
# Usage: catalogue.sh PATH_TO_fl_bench SOURCE_DIR
set -uo pipefail
BENCH="$1"; SRC="$2"; fail=0
psql -X -q -d forgetlsm -c "select 1" >/dev/null 2>&1 || { echo "SKIP: database forgetlsm not reachable"; exit 77; }
W="$(mktemp -d)"; SCHEMA="fl_test_$$"
trap 'psql -X -q -d forgetlsm -c "drop schema if exists $SCHEMA cascade" >/dev/null 2>&1; rm -rf "$W"' EXIT
check() { if [[ "$2" == "$3" ]]; then echo "ok   $1"; else echo "FAIL $1: got [$2] want [$3]"; fail=1; fi; }
sqlv() { psql -X -q -t -A -d forgetlsm -c "set search_path to $SCHEMA; $1"; }
python3 "$SRC/scripts/gen_traces.py" --preset small --seed 3 --out "$W/t.jsonl" 2>/dev/null
for c in B D; do "$BENCH" --trace "$W/t.jsonl" --config "$c" --out "$W/run_$c" --threads 3 --tmax-s 3 >/dev/null || fail=1; done
python3 "$SRC/analysis/load_catalogue.py" --schema "$SCHEMA" --init --experiment PILOT "$W/run_B" "$W/run_D" || fail=1
python3 "$SRC/analysis/load_catalogue.py" --schema "$SCHEMA" "$W/run_D" >/dev/null || fail=1   # reload replaces
check "tables" "$(sqlv "select string_agg(table_name, ',' order by table_name) from information_schema.tables where table_schema = '$SCHEMA'")" \
      "configuration,environment,erasure_timeline,experiment,metric,run"
check "experiments" "$(sqlv "select count(*) from experiment")" "7"
check "runs" "$(sqlv "select string_agg(run_label || ':' || c.name, ',' order by run_label) from run join configuration c using (configuration_id)")" "run_B:B,run_D:D"
check "one environment" "$(sqlv "select count(*) from environment")" "1"
check "timeline rows" "$(sqlv "select count(*) from erasure_timeline")" "20"
check "D completed" "$(sqlv "select completed from run where run_label = 'run_D'")" "10"
check "B key removed (encrypted)" "$(sqlv "select count(*) from erasure_timeline t join run r using (run_id) where r.run_label='run_B' and t.t_key_removed is not null")" "10"
check "metrics exist" "$(sqlv "select count(*) > 40 from metric m join run r using (run_id) where r.run_label='run_D'")" "t"
check "write amplification > 1" "$(sqlv "select value > 1 from metric m join run r using (run_id) where r.run_label='run_D' and name='write_amplification'")" "t"
check "completion fraction D" "$(sqlv "select value from metric m join run r using (run_id) where r.run_label='run_D' and name='completion_fraction'")" "1"
check "seed" "$(sqlv "select seed from run where run_label='run_D'")" "3"
exit $fail
