#!/usr/bin/env bash
# Console UI: Vitest component tests and the production build (P8b, ADR-25). Exits 77
# (ctest SKIP) when ui/node_modules is missing (run `make ui-install` first).
set -uo pipefail
UI="$1/ui"
[[ -d "$UI/node_modules" ]] || { echo "SKIP: ui/node_modules not found (make ui-install)"; exit 77; }
D="$(mktemp -d)"; trap 'rm -rf "$D"' EXIT
cd "$UI" && npx vitest run && npx tsc -b && npx vite build --outDir "$D" --emptyOutDir
