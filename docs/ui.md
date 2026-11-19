# Console UI: how to run it (P8, ADR-24, ADR-25)

The console is a presentation front end. All data comes from the engine through the
bridge (`bridge/`), which drives one `forgetlsm session`. The UI never reads RocksDB, key
files or results files directly.

## One-time setup (no sudo; everything stays inside the repo)

```
make build                                           # engine and CLI
python3 -m venv bridge/.venv
bridge/.venv/bin/pip install -r bridge/requirements.txt
make ui-install                                      # npm ci in ui/
```

## Run it

Two terminals:

```
# 1. bridge + engine (config D, simulated clock, fresh directories in bridge/work)
cd bridge && .venv/bin/python -m forgetlsm_bridge --port 8765

# 2. console (dev server on http://localhost:5173, proxies /api and the WebSocket to :8765)
cd ui && npm run dev
```

Production build instead of the dev server: `make ui-build`, then `cd ui && npx vite preview`
(http://localhost:4173, same proxy).

To put data on the screen, run demo steps through the bridge, for example
`curl -s -XPOST localhost:8765/api/demo/1; curl -s -XPOST localhost:8765/api/demo/2`
(`/api/demo/0` restarts on empty directories), or use the CLI against `bridge/work` while
the bridge is stopped.

## Tests and screenshots

| Command | What it does |
|---|---|
| `make ui-test` | Vitest: as-of input validation, interval geometry, grid drawing |
| `make ui-build` | TypeScript check and production build (ui/dist) |
| `make test` | includes ctest `ui` (tests + build) and `bridge`; both skip when their packages are not installed |
| `make ui-screens` | starts the bridge and `vite preview`, drives the demo, saves PNGs to docs/screens/ at 1280x720 |

Headless Chromium for the screenshots is installed into `ui/.browsers` (gitignored).

## Screens

| Screen | File | State |
|---|---|---|
| App shell: header, navigation, status bar (simulated day, connection) | ui/src/App.tsx | built |
| Timeline | ui/src/screens/Timeline.tsx, components/BitemporalGrid.tsx, components/AsOfControl.tsx | built |
| Records | ui/src/screens/Placeholder.tsx | placeholder (Prompt 18) |
| Erasure, Audit chain, Demo | ui/src/screens/Placeholder.tsx | placeholder (Prompt 18) |
| Results | ui/src/screens/Placeholder.tsx | placeholder (P9) |

Screenshots: docs/screens/timeline-*.png and placeholder-*.png.
