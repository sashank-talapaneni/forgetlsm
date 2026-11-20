# Console UI: how to run it (P8, ADR-24 to ADR-27)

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
| `make ui-test` | Vitest (100): as-of validation, geometry, grid drawing, label fitting and crosshair-safe label placement, parallel reads, command classification, request summary, theme, terminal (slim bar, shortcut, resize, persistence), form validation, erasure stepper mapping, Results data mapping and empty states (Prompt 19) |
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
| Records: subject picker, records table with a preview grid, holds list; forms for insert, correct, retention, hold place and release | ui/src/screens/Records.tsx, components/Form.tsx, lib/validation.ts | built (Prompt 18) |
| Erasure: request form, live seven-step stepper plus CANCELLED, blockers and recheck day, cancel and resume, key card, file check, erased marker, gone and stays | ui/src/screens/Erasure.tsx, components/Stepper.tsx, lib/erasure.ts | built (Prompt 18) |
| Audit chain: live hash-chain strip, Verify with a sweep or the broken link, event details, tamper demo on a copy | ui/src/screens/Audit.tsx, components/ChainStrip.tsx | built (Prompt 18) |
| Demo: the ten steps with narration, Run, real CLI output, a matching live view, presenter mode (arrows, R R, Escape) | ui/src/screens/Demo.tsx | built (Prompt 18) |
| Results | ui/src/screens/Results.tsx | measured fl_bench runs only (results/pilot): erasure timeline, step durations, latency percentiles, write amplification, LSM shape, runs table, empty state (ADR-28) |

Design system: ui/src/design/ (tokens.css, base.css, theme.ts). Dark "strata" by default; the
light theme is a toggle at the bottom of the sidebar.

Screenshots: docs/screens/1440-*.png (main) and 1280-*.png (small window). Prompt 18 added 1440-records*, 1440-erasure-{postponed,paused,completed,cancelled,validation}, 1440-audit{,-verified,-tamper,-broken}, 1440-demo-{start,step2,step4,step9,step10,presenter}, 1440-terminal-expanded, and 1280-{records,erasure,audit,demo}.

Terminal drawer: a slim one-line bar with the last command by default; click it or press ` (Ctrl+` inside a field) to expand; drag the top edge or use ArrowUp/ArrowDown on it to resize (120 to 520 px). Open state and height are remembered in localStorage.
