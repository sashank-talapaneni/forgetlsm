#!/usr/bin/env bash
# Prompt 19 review run (ADR-28): demo twice through the UI, every screen at 1440x900 and 1280x720.
# Starts the bridge (fresh work directory, port 8765) and `vite preview` of the production
# build (port 4173), drives the demo through the bridge, and writes PNGs to docs/screens/.
#   ui/scripts/review.sh [ROUND]   (needs: make build, bridge/.venv, ui/node_modules, ui/.browsers)
set -euo pipefail
UI="$(cd "$(dirname "$0")/.." && pwd)"; ROOT="$(dirname "$UI")"
W="$(mktemp -d)"; PIDS=()
cleanup() { for p in "${PIDS[@]}"; do kill "$p" 2>/dev/null || true; done; wait 2>/dev/null || true; rm -rf "$W"; }
trap cleanup EXIT
(cd "$ROOT/bridge" && exec .venv/bin/python -m forgetlsm_bridge --workdir "$W/engine" --port 8765) > "$W/bridge.log" 2>&1 &
PIDS+=($!)
(cd "$UI" && npm run build --silent > "$W/build.log" 2>&1)
(cd "$UI" && exec npx vite preview --port 4173 --strictPort) > "$W/preview.log" 2>&1 &
PIDS+=($!)
for _ in $(seq 60); do
  curl -sf localhost:8765/api/state > /dev/null && curl -sf localhost:4173/ > /dev/null && break
  sleep 0.5
done
mkdir -p "$ROOT/docs/screens"
cd "$UI" && PLAYWRIGHT_BROWSERS_PATH="$UI/.browsers" node scripts/review.mjs "$ROOT/docs/screens/p19" "${1:-1}"
