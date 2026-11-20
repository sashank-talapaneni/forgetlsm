#!/usr/bin/env bash
# P7a (Prompt 14): every CLI command, usage errors, --json, sim clock persistence, serve.
# Usage: cli_e2e.sh PATH_TO_forgetlsm
set -uo pipefail
BIN="$1"; fail=0
W="$(mktemp -d)"; trap 'rm -rf "$W"' EXIT
F=("$BIN" --db "$W/db" --keys "$W/keys" --log "$W/log" --clock sim)
ok()   { echo "ok   $1"; }
bad()  { echo "FAIL $1"; fail=1; }
check() { if [[ "$2" == "$3" ]]; then ok "$1"; else bad "$1: got [$2] want [$3]"; fi; }
has()  { if [[ "$2" == *"$3"* ]]; then ok "$1"; else bad "$1: [$2] lacks [$3]"; fi; }
j()    { python3 -c 'import json,sys; d=json.load(sys.stdin); print(eval("d"+sys.argv[1]))' "$1"; }
run()  { out="$("${F[@]}" "$@" 2>&1)"; rc=$?; }

# Usage errors exit 2 and name the problem.
run;                                   check "no command exit" "$rc" "2"
run frobnicate;                        check "unknown command exit" "$rc" "2"; has "unknown command" "$out" "unknown command"
run insert --ext S1;                   check "missing argument exit" "$rc" "2"; has "missing argument" "$out" "missing argument valid_from"
run insert --ext S1 --valid-from 2027-13-01 --retention-until 2027-06-30 --payload x
check "bad date exit" "$rc" "2"; has "bad date message" "$out" "valid_from must be a date"
run read --ext S1 --record 1;          check "read without mode" "$rc" "2"
run hold place --ext S1 --scope WEIRD; check "bad scope" "$rc" "2"; has "bad scope message" "$out" "scope must be SUBJECT or RECORD"
run token-status abc;                  check "short token" "$rc" "2"; has "short token message" "$out" "32 hex"
out="$("$BIN" --db "$W/db" insert 2>&1)"; check "missing dirs exit" "$?" "2"

# Sim clock persists between invocations.
run clock show;                         check "clock starts" "$out" "today 2027-01-01 (simulated)"
run insert --ext S000001 --valid-from 2027-01-01 --retention-until 2027-06-30 --payload '{"v":9.2}'
check "insert exit" "$rc" "0"; has "insert text" "$out" "OK record_id "
R="${out#OK record_id }"
run --json insert --ext S000001 --valid-from 2027-01-01 --retention-until 2027-03-31 --payload note
R2="$(echo "$out" | j '["result"]["record_id"]')"
check "json ids are strings" "$(echo "$out" | python3 -c 'import json,sys; print(type(json.load(sys.stdin)["result"]["record_id"]).__name__)')" "str"
run clock advance --to 2027-03-10;      check "advance --to" "$out" "OK today 2027-03-10"
run clock advance --to 2027-03-01;      check "advance backwards" "$rc" "2"
run clock show;                         check "clock persisted" "$out" "today 2027-03-10 (simulated)"
run correct --ext S000001 --record "$R" --valid-from 2027-03-01 --payload '{"v":9.5}'
check "correct exit" "$rc" "0"; has "correct text" "$out" "2 new version(s)"
run correct --ext S000001 --record "$R" --valid-from 2027-03-01 --valid-to 2027-02-01 --payload z
check "invalid interval exit" "$rc" "1"; has "invalid interval" "$out" "INVALID_INTERVAL"
run read --mode history --ext S000001 --record "$R";  has "history 3" "$out" "3 version(s)"
run read --mode bitemporal --ext S000001 --record "$R" --v 2027-03-05 --k 2027-03-06; has "step 3 first" "$out" '{"v":9.2}'
run read --mode bitemporal --ext S000001 --record "$R" --v 2027-03-05 --k 2027-03-11; has "step 3 second" "$out" '{"v":9.5}'
run read --mode current --ext S000001 --record "$R";  has "current" "$out" '{"v":9.5}'
run read --mode valid --ext S000001 --record "$R" --v 2027-02-01; has "valid at" "$out" '{"v":9.2}'
run read --mode known --ext S000001 --record "$R" --k 1804291200000000; has "known at us" "$out" "1 version(s)"
run read --mode current --ext S999999 --record "$R";  check "unknown subject exit" "$rc" "1"; has "not found" "$out" "NOT_FOUND"
run retention set --ext S000001 --record "$R2" --until 2027-04-30; check "retention set" "$out" "OK"
run describe S000001;                  has "describe retention" "$out" "retention_until 2027-04-30"
TOKEN="$("${F[@]}" --json describe S000001 | j '["result"]["token"]')"
run token-status "$TOKEN";             check "token active" "$out" "ACTIVE"
run hold place --ext S000001 --scope RECORD --record "$R2"; has "hold place" "$out" "OK hold_id "
H="${out#OK hold_id }"
run hold release "$H";                 check "hold release" "$out" "OK"
run hold release "$H";                 check "release twice exit" "$rc" "1"

# Erasure: postponed, cancel, request again with stop-after, resume, cleanup.
run erase request S000001;             has "erase request" "$out" "OK request_id "
Q="${out#OK request_id }"
run erase status "$Q";                 has "postponed" "$out" "state POSTPONED"
has "both blockers (record 1)" "$out" "RETENTION_ACTIVE on record $R "
has "both blockers (record 2)" "$out" "RETENTION_ACTIVE on record $R2 "
run erase cancel "$Q";                 check "cancel" "$out" "OK"
run erase cancel "$Q";                 check "cancel twice exit" "$rc" "1"; has "not cancellable" "$out" "NOT_CANCELLABLE"
run clock advance --to 2027-07-01
run erase request S000001 --stop-after block; Q2="${out#OK request_id }"
run erase status "$Q2";                has "paused" "$out" "ACCESS_BLOCKED (paused"
run read --mode current --ext S000001 --record "$R"; check "erased exit" "$rc" "1"; has "erased" "$out" "ERASED"
run insert --ext S000001 --valid-from 2027-01-01 --retention-until 2027-06-30 --payload y; has "erasing" "$out" "SUBJECT_ERASING"
run erase list;                        has "list" "$out" "2 request(s)"
run --hold-cleanup erase resume "$Q2"; check "resume" "$out" "OK"
run --hold-cleanup erase status "$Q2"; has "held cleanup" "$out" "state CLEANUP_PENDING"
run --hold-cleanup inspect-files "$TOKEN"; has "hits before" "$out" "SST_HITS"
run erase status "$Q2";                has "completed" "$out" "state COMPLETED"
run inspect-files "$TOKEN";            has "hits after" "$out" "PASS  hits 0"
run token-status "$TOKEN";             has "token erased" "$out" "ERASED request $Q2 state COMPLETED"
run read --mode current --ext S000001 --record "$R"; has "not found after tombstone" "$out" "NOT_FOUND"
run verify-log;                        has "verify ok" "$out" "OK ("
run log events --limit 2;              check "log events" "$out" "2 event(s)"
run stats;                             has "stats" "$out" '"rocksdb_tickers"'
python3 - "$W/log/log/audit.jsonl" <<'PY'
import sys; p=sys.argv[1]; L=open(p).read().split("\n"); i=next(n for n,l in enumerate(L) if '"ACCESS_BLOCKED"' in l)
L[i]=L[i].replace('"real_time":1','"real_time":2',1); open(p,"w").write("\n".join(L))
PY
run verify-log; check "tampered exit" "$rc" "1"; has "hash mismatch" "$out" "HASH_MISMATCH at seq"
run --json verify-log; check "tampered json outcome" "$(echo "$out" | j '["result"]["outcome"]')" "HASH_MISMATCH"

# serve: one JSON line in, one out; id echoed; errors as USAGE.
S="$W/s"; "$BIN" --db "$S/db" --keys "$S/keys" --log "$S/log" --clock sim serve > "$W/serve.out" 2>&1 <<'IN'
{"id":1,"op":"clock_now"}
{"id":2,"op":"insert_record","external_id":"S000002","valid_from":"2027-01-01","retention_until":"2027-01-01","payload":"p"}
not json
{"id":"x","op":"nope"}
{"id":4,"op":"advance_clock","days":2}
{"id":5,"op":"describe_subject","external_id":"S000002"}
{"id":6,"op":"request_erasure","external_id":"S000002"}
{"id":7,"op":"list_requests"}
{"id":8,"op":"audit_events","after_seq":0}
{"id":9,"op":"verify_log"}
IN
check "serve exit" "$?" "0"
check "serve lines" "$(wc -l < "$W/serve.out")" "10"
line() { sed -n "${1}p" "$W/serve.out"; }
check "serve clock" "$(line 1 | j '["result"]["today"]')" "2027-01-01"
check "serve id echo" "$(line 2 | j '["id"]')" "2"
check "serve bad json" "$(line 3 | j '["status"]')" "USAGE"
check "serve unknown op" "$(line 4 | j '["status"]') $(line 4 | j '["id"]')" "USAGE x"
check "serve advance" "$(line 5 | j '["result"]["today"]')" "2027-01-03"
check "serve describe" "$(line 6 | j '["result"]["records"].__len__()')" "1"
check "serve erasure completes" "$(line 8 | j '["result"]["requests"][0]["state"]')" "COMPLETED"
has "serve in-process latency" "$(line 8 | j '["result"]["requests"][0]["latency_us"]["authorized_to_clean"]')" ""
[[ "$(line 8 | j '["result"]["requests"][0]["latency_us"]["authorized_to_clean"]')" =~ ^[0-9]+$ ]] && ok "serve latency measured" || bad "serve latency"
check "serve events" "$(line 9 | j '["result"]["events"][0]["event_type"]')" "ERASURE_REQUESTED"
check "serve verify" "$(line 10 | j '["result"]["ok"]')" "True"
check "serve clock persisted" "$(cat "$S/log/sim_clock")" "2027-01-03"

# session: one engine process, JSON-array command lines, "@@end RC" after each (ADR-20).
X="$W/x"; "$BIN" --db "$X/db" --keys "$X/keys" --log "$X/log" --clock sim session > "$W/session.out" 2>&1 <<'IN'
["clock","advance","--days","3"]
["--json","insert","--ext","S000003","--valid-from","2027-01-01","--retention-until","2027-01-01","--payload","{\"a\":1}"]
["bogus"]
["cleanup","pause"]
["erase","request","S000003"]
["erase","list"]
["cleanup","run"]
["erase","list"]
IN
check "session exit" "$?" "0"
check "session ends" "$(grep -c '^@@end ' "$W/session.out")" "8"
has "session text" "$(sed -n 1p "$W/session.out")" "OK today 2027-01-04"
check "session json" "$(sed -n 3p "$W/session.out" | j '["status"]')" "OK"
check "session usage rc" "$(grep '^@@end ' "$W/session.out" | sed -n 3p)" "@@end 2"
has "session cleanup held" "$(cat "$W/session.out")" "CLEANUP_PENDING"
has "session cleanup ran" "$(tail -3 "$W/session.out")" "COMPLETED"
# --cleanup-deadline-s (ADR-30): validated; sets the deadline stored at authorization.
G=("$BIN" --db "$W/d2/db" --keys "$W/d2/keys" --log "$W/d2/log" --clock sim)
out="$("${G[@]}" --cleanup-deadline-s 0 clock show 2>&1)"; check "deadline zero exit" "$?" "2"; has "deadline zero message" "$out" "--cleanup-deadline-s must be"
out="$("${G[@]}" --cleanup-deadline-s abc clock show 2>&1)"; check "deadline text exit" "$?" "2"
out="$("${G[@]}" --cleanup-deadline-s 2>&1)"; check "deadline missing exit" "$?" "2"
"${G[@]}" insert --ext S000009 --valid-from 2026-12-01 --retention-until 2027-01-01 --payload '{"v":1}' > /dev/null
before=$(python3 -c 'import time; print(int(time.time()*1e6))')
"${G[@]}" --hold-cleanup --cleanup-deadline-s 120 erase request S000009 > /dev/null
req=$("${G[@]}" --hold-cleanup --json erase list | j '["result"]["requests"][0]["request_id"]')
dl=$("${G[@]}" --hold-cleanup --json erase status "$req" | j '["result"]["deadline_real_us"]')
check "deadline is authorization + 120 s" "$(python3 -c "import sys; d=($dl-$before)/1e6; print(119 <= d <= 125)")" "True"
dl5=$( "${G[@]}" --hold-cleanup --json erase status "$req" | j '["result"]["state"]')
check "request held at cleanup" "$dl5" "CLEANUP_PENDING"
exit $fail
