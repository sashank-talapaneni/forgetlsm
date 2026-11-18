#!/usr/bin/env bash
# Runs the full T1 profile (seeds 1-100 x 10,000 ops) in batches, resumably.
# After each batch it appends one line to the "Full T1 progress" section at the
# end of STATUS.md, commits STATUS.md and pushes, so a shutdown loses at most
# one batch. On restart it continues after the last passed batch recorded there.
# It stops at the first failed batch (the failure is recorded and committed too).
#
#   FL_JOBS=3 BATCH=3 nohup scripts/t1_batches.sh > /tmp/t1-batches.log 2>&1 &
set -u
cd "$(dirname "$0")/.."
BATCH=${BATCH:-3}
export FL_JOBS=${FL_JOBS:-3}
BIN=build/tests/forgetlsm_t1_full
LOGDIR=${LOGDIR:-/tmp/forgetlsm-t1}
mkdir -p "$LOGDIR"
[ -x "$BIN" ] || { echo "missing $BIN: run make build first"; exit 2; }

# Highest last seed of a passed batch, from lines "- seeds A-B: PASSED ...".
done_upto=$(grep -oE '^- seeds [0-9]+-[0-9]+: PASSED' STATUS.md | sed -E 's/.*-([0-9]+): PASSED/\1/' | sort -n | tail -1)
first=$(( ${done_upto:-0} + 1 ))

while [ "$first" -le 100 ]; do
  last=$(( first + BATCH - 1 )); [ "$last" -gt 100 ] && last=100
  log="$LOGDIR/seeds-$first-$last.log"
  echo "=== seeds $first-$last start $(date -Is)"
  start=$(date +%s)
  T1_SEEDS="$first-$last" nice -n 10 "$BIN" --gtest_filter=Differential.FullT1Profile > "$log" 2>&1
  rc=$?
  secs=$(( $(date +%s) - start ))
  summary=$(grep -m1 '^T1 full profile' "$log" || echo "no summary line (exit $rc)")
  if [ "$rc" -eq 0 ] && grep -q '\[  PASSED  \] 1 test' "$log"; then
    line="- seeds $first-$last: PASSED in ${secs} s, FL_JOBS=$FL_JOBS, $(date -I). $summary"
  else
    line="- seeds $first-$last: FAILED (exit $rc) after ${secs} s, $(date -I). Log: $log. $(grep -m3 -E 'FAILED|Failure|seed [0-9]+:' "$log" | tr '\n' ' ')"
  fi
  echo "$line"
  echo "$line" >> STATUS.md
  git add STATUS.md
  git commit -q -m "phase 1b: T1 full profile seeds $first-$last $( [ "$rc" -eq 0 ] && echo passed || echo FAILED )

Co-Authored-By: Claude Opus 5.5 <noreply@anthropic.com>" || echo "commit failed"
  git push -q || echo "push failed (will retry next batch)"
  [ "$rc" -eq 0 ] || { echo "=== stopping: seeds $first-$last failed"; exit 1; }
  first=$(( last + 1 ))
done
echo "=== all seeds 1-100 passed $(date -Is)"
