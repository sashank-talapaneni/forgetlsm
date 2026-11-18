#!/usr/bin/env bash
# Runs the full T4 crash profile (runs 1-200, docs/evaluation.md T4) in batches, resumably.
# One crash child at a time (tests/crash_test.cpp), under nice -n 10.
# After each batch it appends one line to the "Full T4 progress" section at the
# end of STATUS.md, commits STATUS.md and pushes, so a shutdown loses at most
# one batch. On restart it continues after the last passed batch recorded there.
# It stops at the first failed batch (the failure is recorded and committed too).
#
# Guard before every batch (the laptop shut down from heat at 22 threads):
#   - charger unplugged (AC online = 0): wait until it is plugged back in;
#   - CPU package above HOT_C (90 C): wait until it is below COOL_C (75 C).
# Both are checked every 10 s and rechecked together before the batch starts.
# The guard acts between batches only; a running batch is not paused.
# Default 20 runs per batch (about 3 s each). The T4 test is single-threaded.
# MAX_BATCHES=N stops after N batches (to look at the time per batch first).
#
#   FL_JOBS=3 BATCH=20 scripts/t4_batches.sh > /tmp/t4-batches.log 2>&1
set -u
cd "$(dirname "$0")/.."
BATCH=${BATCH:-20}
MAX_BATCHES=${MAX_BATCHES:-0}   # 0 = no limit
batches=0
export FL_JOBS=${FL_JOBS:-3}
LAST_RUN=200   # full T4 profile = runs 1-200 (docs/evaluation.md T4)
HOT_C=${HOT_C:-90}
COOL_C=${COOL_C:-75}
AC_FILE=${AC_FILE:-/sys/class/power_supply/AC0/online}
BIN=build/tests/forgetlsm_t4_full
LOGDIR=${LOGDIR:-/tmp/forgetlsm-t4}
mkdir -p "$LOGDIR"
[ -x "$BIN" ] || { echo "missing $BIN: run make build first"; exit 2; }

# CPU package temperature file (thermal zone of type x86_pkg_temp), if any.
TEMP_FILE=""
for z in /sys/class/thermal/thermal_zone*; do
  [ "$(cat "$z/type" 2>/dev/null)" = x86_pkg_temp ] && { TEMP_FILE="$z/temp"; break; }
done
[ -n "$TEMP_FILE" ] || echo "warning: no x86_pkg_temp thermal zone; heat guard disabled"
[ -r "$AC_FILE" ] || echo "warning: $AC_FILE not readable; charger guard disabled"

pkg_temp() { [ -n "$TEMP_FILE" ] && echo $(( $(cat "$TEMP_FILE") / 1000 )) || echo 0; }
on_ac() { [ ! -r "$AC_FILE" ] || [ "$(cat "$AC_FILE")" = 1 ]; }

guard() {
  while :; do
    if ! on_ac; then
      echo "--- paused: charger unplugged $(date -Is)"
      until on_ac; do sleep 10; done
      echo "--- charger back $(date -Is)"
      continue
    fi
    t=$(pkg_temp)
    if [ "$t" -gt "$HOT_C" ]; then
      echo "--- paused: CPU package ${t} C > ${HOT_C} C $(date -Is)"
      until [ "$(pkg_temp)" -lt "$COOL_C" ]; do sleep 10; done
      echo "--- cooled to $(pkg_temp) C $(date -Is)"
      continue
    fi
    return
  done
}

# Highest last run of a passed batch, from lines "- T4 runs A-B: PASSED ...".
done_upto=$(grep -oE '^- T4 runs [0-9]+-[0-9]+: PASSED' STATUS.md | sed -E 's/.*-([0-9]+): PASSED/\1/' | sort -n | tail -1)
first=$(( ${done_upto:-0} + 1 ))

while [ "$first" -le "$LAST_RUN" ]; do
  last=$(( first + BATCH - 1 )); [ "$last" -gt "$LAST_RUN" ] && last=$LAST_RUN
  log="$LOGDIR/runs-$first-$last.log"
  guard
  echo "=== T4 runs $first-$last start $(date -Is), CPU package $(pkg_temp) C"
  start=$(date +%s)
  T4_RUNS="$first-$last" nice -n 10 "$BIN" --gtest_filter=CrashT4.FullProfile > "$log" 2>&1
  rc=$?
  secs=$(( $(date +%s) - start ))
  summary=$(grep -m1 '^T4 runs [0-9]*-[0-9]*:' "$log" || echo "no summary line (exit $rc)")
  if [ "$rc" -eq 0 ] && grep -q '\[  PASSED  \] 1 test' "$log"; then
    line="- T4 runs $first-$last: PASSED in ${secs} s, FL_JOBS=$FL_JOBS, $(date -I). $summary"
  else
    line="- T4 runs $first-$last: FAILED (exit $rc) after ${secs} s, $(date -I). Log: $log. $(grep -m3 -E 'FAILED|Failure' "$log" | tr '\n' ' ')"
  fi
  echo "$line"
  echo "$line" >> STATUS.md
  git add STATUS.md
  git commit -q -m "phase 2b: T4 full profile runs $first-$last $( [ "$rc" -eq 0 ] && echo passed || echo FAILED )

Co-Authored-By: Claude Opus 5.5 <noreply@anthropic.com>" || echo "commit failed"
  git push -q || echo "push failed (will retry next batch)"
  [ "$rc" -eq 0 ] || { echo "=== stopping: T4 runs $first-$last failed"; exit 1; }
  first=$(( last + 1 ))
  batches=$(( batches + 1 ))
  if [ "$MAX_BATCHES" -gt 0 ] && [ "$batches" -ge "$MAX_BATCHES" ] && [ "$first" -le "$LAST_RUN" ]; then
    echo "=== stopping after $batches batch(es) (MAX_BATCHES); next run $first"
    exit 0
  fi
done
echo "=== all T4 runs 1-$LAST_RUN passed $(date -Is)"
