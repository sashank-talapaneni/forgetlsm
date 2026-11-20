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

# Prompt 19b (ADR-29): every added constraint exists and rejects a row that breaks it.
check "constraints" "$(sqlv "select count(*) from pg_constraint k join pg_namespace n on n.oid = k.connamespace where n.nspname = '$SCHEMA' and k.contype in ('c', 'u')")" "31"
rejects() {  # NAME SQL: the statement must fail, naming constraint NAME
  local out; out="$(psql -X -q -d forgetlsm -c "set search_path to $SCHEMA; $2" 2>&1)"
  if [[ "$out" == *"violates"*"\"$1\""* ]]; then echo "ok   rejects $1"; else echo "FAIL rejects $1: $out"; fail=1; fi
}
RUN="(select run_id from run where run_label = 'run_D')"
TL="insert into erasure_timeline (run_id, seq, request_id, state, t_request, t_authorized, t_blocked, t_key_removed, t_tombstoned, t_clean, censored)"
rejects experiment_id_known "insert into experiment values ('E7', 'q', 'v', 'm', 'A-D')"
rejects configuration_letter_encrypt "insert into configuration (name, encrypt, cleanup, cleanup_budget, coalesce, cleanup_deadline_s, filecheck_poll_ms) values ('A', true, 'background', 1, false, 5, 1000)"
rejects configuration_letter_cleanup "insert into configuration (name, encrypt, cleanup, cleanup_budget, coalesce, cleanup_deadline_s, filecheck_poll_ms) values ('C', false, 'background', 1, false, 5, 1000)"
rejects configuration_budget_positive "insert into configuration (name, encrypt, cleanup, cleanup_budget, coalesce, cleanup_deadline_s, filecheck_poll_ms) values ('D', true, 'prioritized', 0, false, 5, 1000)"
rejects environment_commit_hex "update environment set git_commit = 'not-a-commit'"
rejects run_completed_plus_censored "update run set completed = completed + 1 where run_label = 'run_D'"
rejects run_threads_positive "update run set threads = 0 where run_label = 'run_D'"
rejects run_trace_sha256_hex "update run set trace_sha256 = 'abc' where run_label = 'run_D'"
rejects timeline_state_known "$TL values ($RUN, 999001, '1', 'DONE', 0, 1, 2, 3, 4, 5, true)"
rejects timeline_steps_in_order "$TL values ($RUN, 999002, '2', 'COMPLETED', 100, 50, 60, 70, 80, 90, false)"
rejects timeline_censored_iff_not_completed "$TL values ($RUN, 999003, '3', 'COMPLETED', 0, 1, 2, 3, 4, 5, true)"
rejects timeline_completed_has_clean "$TL values ($RUN, 999004, '4', 'COMPLETED', 0, 1, 2, 3, 4, null, false)"
rejects timeline_request_id_digits "$TL values ($RUN, 999005, 'abc', 'REQUESTED', 0, null, null, null, null, null, true)"
rejects timeline_request_once_per_run "$TL select run_id, seq + 1000000, request_id, state, t_request, t_authorized, t_blocked, t_key_removed, t_tombstoned, t_clean, censored from erasure_timeline where run_id = $RUN limit 1"
rejects metric_unit_known "insert into metric values ($RUN, 'all', '-', 'x', 1, 'parsecs')"
rejects metric_value_nonnegative "insert into metric values ($RUN, 'all', '-', 'y', -1, 'us')"
rejects erasure_timeline_run_id_fkey "$TL values (99999, 1, '1', 'REQUESTED', 0, null, null, null, null, null, true)"
exit $fail
