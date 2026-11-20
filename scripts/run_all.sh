#!/usr/bin/env bash
# Experiments E1-E6 (docs/evaluation.md section 3, ADR-31): three runs per cell, resumable,
# heat guard, every finished run loaded into the PostgreSQL catalogue (schema experiments).
#   scripts/run_all.sh [--only E1,E2,E3] [--dry-run]       (FL_BENCH=path/to/fl_bench, FL_JOBS=3)
# Rerun the same command to continue after an interruption; finished runs are skipped.
set -euo pipefail
exec python3 "$(cd "$(dirname "$0")" && pwd)/run_all.py" "$@"
