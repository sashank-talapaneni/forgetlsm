#!/usr/bin/env bash
# The ten-step demo of docs/evaluation.md section 2 (P7b, Prompt 15; ADR-1, ADR-17, ADR-20).
#
#   scripts/demo.sh [--bin PATH_TO_forgetlsm] [--keep DIR]
#
# Fresh directories, configuration D (encryption on, prioritized cleanup), simulated
# clock, one synthetic subject S000001. Every step prints the CLI command it runs and the
# engine's real output. Values that differ run to run (the random subject token
# and the wall-clock latencies on "timing" lines) are masked by scripts/demo_check.sh
# before the comparison with tests/e2e/demo.expected.
set -uo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BIN="$ROOT/build/src/cli/forgetlsm"
KEEP=""
while [[ $# -gt 0 ]]; do
  case "$1" in
    --bin) BIN="$2"; shift 2 ;;
    --keep) KEEP="$2"; shift 2 ;;
    *) echo "usage: demo.sh [--bin PATH] [--keep DIR]" >&2; exit 2 ;;
  esac
done
[[ -x "$BIN" ]] || { echo "demo.sh: $BIN not found; run make build" >&2; exit 2; }
if [[ -n "$KEEP" ]]; then W="$KEEP"; rm -rf "$W"; mkdir -p "$W"; else W="$(mktemp -d)"; trap 'rm -rf "$W"' EXIT; fi
DIRS=(--db "$W/db" --keys "$W/keys" --log "$W/log")
CFG=(--clock sim --encrypt on --cleanup prioritized)

# One engine process per "session" (ADR-20): steps 1-6 run in the first, step 7 restarts
# the engine, steps 7-10 run in the second. Each command line goes to the session as a
# JSON array of words; the session prints its output and "@@end RC".
start_engine() { coproc ENGINE { exec "$BIN" "${DIRS[@]}" "${CFG[@]}" session 2>&1; }; }
stop_engine() { exec {ENGINE[1]}>&-; wait "$ENGINE_PID" 2>/dev/null; }
json_words() {
  local out="[" sep="" w
  for w in "$@"; do w="${w//\\/\\\\}"; w="${w//\"/\\\"}"; out+="$sep\"$w\""; sep=","; done
  printf '%s]\n' "$out"
}
# send WORDS...: run one command in the engine, print its output (and the exit status if not 0).
send() {
  json_words "$@" >&"${ENGINE[1]}"
  local line
  while IFS= read -r line <&"${ENGINE[0]}"; do
    if [[ "$line" == "@@end "* ]]; then
      [[ "${line#@@end }" != 0 ]] && echo "(exit ${line#@@end })"
      return 0
    fi
    echo "$line"
  done
  echo "demo.sh: the engine stopped" >&2; exit 1
}
# fl ARGS...: print the command as typed (directories omitted), then its output.
fl() { echo "\$ forgetlsm $*"; send "$@"; }
# flj VAR EXPR ARGS...: run quietly with --json and set VAR to one field of the response.
# (Coprocess descriptors are not visible in subshells, so no $(...) around send.)
flj() {
  local var="$1" expr="$2"; shift 2
  send --json "$@" > "$W/.reply"
  printf -v "$var" '%s' "$(head -1 "$W/.reply" | python3 -c 'import json,sys; d=json.load(sys.stdin); v=eval("d"+sys.argv[1]); print(v if isinstance(v, str) else json.dumps(v))' "$expr")"
}
step() { echo; echo "== Step $1: $2"; }
keys_listing() { (cd "$W/keys" && ls -1 2>/dev/null) | sed 's/^/  key file /'; [[ -z "$(ls -A "$W/keys" 2>/dev/null)" ]] && echo "  (no key files)"; return 0; }

echo "ForgetLSM demo: configuration D (encryption on, prioritized cleanup), simulated clock, subject S000001"
echo "-- engine started (forgetlsm session) --"
start_engine

step 1 "Clock 2027-01-01. Insert the CGPA record (9.2) and the advisory-note record"
fl clock show
fl insert --ext S000001 --valid-from 2027-01-01 --retention-until 2027-06-30 --policy-class 0 --payload '{"field":"cgpa","value":9.2}'
fl insert --ext S000001 --valid-from 2027-01-01 --retention-until 2027-03-31 --policy-class 0 --payload '{"field":"advisory_note","text":"meet the programme advisor"}'
flj CGPA '["result"]["records"][0]["record_id"]' describe S000001
flj NOTE '["result"]["records"][1]["record_id"]' describe S000001
echo "CGPA record $CGPA, advisory-note record $NOTE"
fl read --mode history --ext S000001 --record "$CGPA"

step 2 "Advance to 2027-03-10. Correct CGPA to 9.5 effective 2027-03-01"
fl clock advance --to 2027-03-10
fl correct --ext S000001 --record "$CGPA" --valid-from 2027-03-01 --payload '{"field":"cgpa","value":9.5}'
fl read --mode history --ext S000001 --record "$CGPA"

step 3 "Query (v 2027-03-05, k 2027-03-06), then (v 2027-03-05, k 2027-03-11)"
fl read --mode bitemporal --ext S000001 --record "$CGPA" --v 2027-03-05 --k 2027-03-06
fl read --mode bitemporal --ext S000001 --record "$CGPA" --v 2027-03-05 --k 2027-03-11

step 4 "Advance to 2027-03-15. Request erasure (stop after the block, ADR-1)"
fl clock advance --to 2027-03-15
fl erase request S000001 --stop-after block
flj REQ '["result"]["requests"][0]["request_id"]' erase list
flj TOKEN '["result"]["token"]' erase status "$REQ"
fl erase status "$REQ"
echo "Every blocker on 2027-03-15: the CGPA record (retention_until 2027-06-30) and the advisory note (retention_until 2027-03-31); recheck_day is the later date."
echo "Key directory now:"
KEYS_AT_STEP4="$(keys_listing)"
echo "$KEYS_AT_STEP4"
fl read --mode current --ext S000001 --record "$CGPA"

step 5 "Advance to 2027-06-01. Place a SUBJECT hold. Advance to 2027-07-01"
fl clock advance --to 2027-06-01
fl hold place --ext S000001 --scope SUBJECT
flj HOLD '["result"]["holds"][0]["hold_id"]' describe S000001
fl clock advance --to 2027-07-01
fl erase status "$REQ"

step 6 "Release the hold"
fl hold release "$HOLD"
fl erase status "$REQ"

step 7 "Repeat the step 3 queries, try a correction, restart, repeat the queries"
fl read --mode bitemporal --ext S000001 --record "$CGPA" --v 2027-03-05 --k 2027-03-06
fl read --mode bitemporal --ext S000001 --record "$CGPA" --v 2027-03-05 --k 2027-03-11
fl correct --ext S000001 --record "$CGPA" --valid-from 2027-07-01 --payload '{"field":"cgpa","value":9.9}'
echo "-- engine stopped; engine restarted (recovery from disk) --"
stop_engine
start_engine
fl read --mode bitemporal --ext S000001 --record "$CGPA" --v 2027-03-05 --k 2027-03-06
fl read --mode bitemporal --ext S000001 --record "$CGPA" --v 2027-03-05 --k 2027-03-11
fl erase status "$REQ"

step 8 "Resume the erasure; compare the key directory with step 4"
fl cleanup pause
fl erase resume "$REQ"
fl erase status "$REQ"
echo "Key directory at step 4:"
echo "$KEYS_AT_STEP4"
echo "Key directory now:"
keys_listing
fl read --mode current --ext S000001 --record "$CGPA"
fl token-status "$TOKEN"

step 9 "inspect-files, let the scheduler run the cleanup job, inspect-files again"
fl inspect-files "$TOKEN"
fl cleanup run
fl erase status "$REQ"
echo "The cleanup job's own file check, from its CLEANUP_COMPLETED event in the audit log (ADR-21):"
flj CHECK '["result"]["events"]' log events
python3 -c '
import json, sys
for e in json.loads(sys.argv[1]):
    if e.get("event_type") == "CLEANUP_COMPLETED":
        d = e["details"]
        print("  CLEANUP_COMPLETED seq %d: hits %s  files_scanned %s  entries_scanned %s  external_id_checked %s"
              % (e["seq"], d["hits"], d["files_scanned"], d["entries_scanned"], str(d["external_id_checked"]).lower()))
' "$CHECK"
fl inspect-files "$TOKEN"
echo "Note: after COMPLETED the 1 write-ahead-log hit is the COMPLETED state record itself (its Q entry holds the token), which spec section 7 allows."
fl token-status "$TOKEN"
echo "access-removal latency = authorized -> key removed; managed-file erasure latency = authorized -> file check"
echo "passed. Both include the stop-after pause of steps 6-8 here; the timing lines above give each segment."

step 10 "verify-log; flip one byte in the log; verify-log again"
fl verify-log
LOG="$W/log/log/audit.jsonl"
SEQ="$(python3 - "$LOG" <<'PY'
import sys
p = sys.argv[1]
lines = open(p, "rb").read().split(b"\n")
i = next(n for n, l in enumerate(lines) if b'"event_type":"ACCESS_BLOCKED"' in l)
l = bytearray(lines[i]); j = l.index(b'"real_time":') + len(b'"real_time":')
l[j] = ord("1") if l[j] != ord("1") else ord("2")   # one digit of real_time changes
lines[i] = bytes(l); open(p, "wb").write(b"\n".join(lines))
print(lines[i].split(b'"seq":')[1].split(b",")[0].decode())
PY
)"
echo "flipped one byte of the ACCESS_BLOCKED event (seq $SEQ) in log/audit.jsonl"
fl verify-log
stop_engine
echo
echo "Demo finished."
