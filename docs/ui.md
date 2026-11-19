# Console UI: how to run it (P8, ADR-24, ADR-25, ADR-26)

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
| `make ui-test` | Vitest (51): as-of validation, geometry, grid drawing, label fitting, parallel reads, command classification, request summary, theme, terminal |
| `make ui-build` | TypeScript check and production build (ui/dist) |
| `make test` | includes ctest `ui` (tests + build) and `bridge`; both skip when their packages are not installed |
| `make ui-screens` | starts the bridge and `vite preview`, drives the demo, saves PNGs to docs/screens/ at 1440x900 and 1280x720, and the keyboard focus audit docs/screens/focus-audit.txt |

Headless Chromium for the screenshots is installed into `ui/.browsers` (gitignored).

## Screens

| Screen | File | State |
|---|---|---|
| App shell: side navigation, config card, theme toggle, engine terminal drawer (status: connection, simulated day, demo step) | ui/src/App.tsx, components/Terminal.tsx, components/Toasts.tsx | built |
| Overview (default): simulated day, configuration, erasure counts, recent requests, audit count, demo progress | ui/src/screens/Overview.tsx | built |
| Timeline: tabs per record and an "All records" wall, as-of reads, version table | ui/src/screens/Timeline.tsx, components/BitemporalGrid.tsx, components/AsOfControl.tsx | built |
| Records | ui/src/screens/Placeholder.tsx | placeholder (Prompt 18) |
| Erasure, Audit chain, Demo | ui/src/screens/Placeholder.tsx | placeholder (Prompt 18) |
| Results | ui/src/screens/Placeholder.tsx | placeholder (P9) |

Design system: ui/src/design/ (tokens.css, base.css, theme.ts). Dark "strata" by default; the
light theme is a toggle at the bottom of the sidebar.

Screenshots: docs/screens/1440-*.png (main) and 1280-*.png (small window).
