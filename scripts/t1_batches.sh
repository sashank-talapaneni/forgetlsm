#!/usr/bin/env bash
# Runs the full T1 profile (seeds 1-60 x 10,000 ops; reduced from 1-100, docs/decisions.md ADR-7)
# in batches, resumably.
# After each batch it appends one line to the "Full T1 progress" section at the
# end of STATUS.md, commits STATUS.md and pushes, so a shutdown loses at most
# one batch. On restart it continues after the last passed batch recorded there.
# It stops at the first failed batch (the failure is recorded and committed too).
#
# Guard before every batch (the laptop shut down from heat at 22 threads):
#   - charger unplugged (AC online = 0): wait until it is plugged back in;
#   - CPU package above HOT_C (90 C): wait until it is below COOL_C (75 C).
# Both are checked every 10 s and rechecked together before the batch starts.
# The guard acts between batches only; a running batch is not paused.
# Default 3 threads x 3 seeds: the session runs under a 3-CPU quota (set on purpose).
#
#   FL_JOBS=3 BATCH=3 nohup scripts/t1_batches.sh > /tmp/t1-batches.log 2>&1 &
set -u
cd "$(dirname "$0")/.."
BATCH=${BATCH:-3}
export FL_JOBS=${FL_JOBS:-3}
LAST_SEED=60   # full T1 profile = seeds 1-60 (ADR-7)
HOT_C=${HOT_C:-90}
COOL_C=${COOL_C:-75}
AC_FILE=${AC_FILE:-/sys/class/power_supply/AC0/online}
BIN=build/tests/forgetlsm_t1_full
LOGDIR=${LOGDIR:-/tmp/forgetlsm-t1}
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

# Highest last seed of a passed batch, from lines "- seeds A-B: PASSED ...".
done_upto=$(grep -oE '^- seeds [0-9]+-[0-9]+: PASSED' STATUS.md | sed -E 's/.*-([0-9]+): PASSED/\1/' | sort -n | tail -1)
first=$(( ${done_upto:-0} + 1 ))

while [ "$first" -le "$LAST_SEED" ]; do
  last=$(( first + BATCH - 1 )); [ "$last" -gt "$LAST_SEED" ] && last=$LAST_SEED
  log="$LOGDIR/seeds-$first-$last.log"
  guard
  echo "=== seeds $first-$last start $(date -Is), CPU package $(pkg_temp) C"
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
echo "=== all seeds 1-$LAST_SEED passed $(date -Is)"
