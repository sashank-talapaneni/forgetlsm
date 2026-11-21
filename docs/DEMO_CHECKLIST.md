# Demo checklist

Use this before and during a live demo. Everything runs locally; nothing is loaded from the internet. Laptop screen 1440x900 (1280x720 also works). The console is dark by default.

## The day before

- [ ] `git pull` and `make test`. It should report `100% tests passed, 0 tests failed out of 266`.
- [ ] `make demo` passes. This is also your fallback (see "If something fails").
- [ ] `make ui-build` succeeds.
- [ ] Charge the laptop. Close heavy apps (builds use 3 jobs by design; the laptop overheats on all cores).
- [ ] For the Results screen: `ls results/` shows E1 ... E6 (the experiment runs, about 6 hours to make with `scripts/run_all.py`) and optionally `pilot/` (A_1000, B_1000, C_1000, D_1000 and D_10000). `results/` is not in git, so run the demo on the laptop that made the runs. Without them the Results screen shows its "No measured runs" empty state, which is correct but less interesting.

## Start everything (about 2 minutes)

Use three terminals, all started in the repository root.

**1. PostgreSQL** (only needed for the SQL part of the talk; the console does not use it)

```bash
pg_isready                                     # expect: /var/run/postgresql:5432 - accepting connections
sudo systemctl start postgresql                # only if pg_isready says "no response"
PGOPTIONS='-c search_path=pilot' psql -d forgetlsm -c 'select run_label, completed, requests from run order by run_id'
```

If the `pilot` schema is missing, reload it (3 seconds):

```bash
psql -d forgetlsm -c 'DROP SCHEMA IF EXISTS pilot CASCADE'
python3 analysis/load_catalogue.py --schema pilot --init --experiment PILOT \
    results/pilot/A_1000 results/pilot/B_1000 results/pilot/C_1000 results/pilot/D_1000 results/pilot/D_10000
```

**2. Bridge + engine** (terminal 2; leave it running)

```bash
cd bridge && .venv/bin/python -m forgetlsm_bridge --port 8765
```

It empties `bridge/work` and starts a fresh engine (configuration D, simulated clock at 2027-01-01). Check it from another terminal: `curl -s localhost:8765/api/state` should print JSON with `"today":"2027-01-01"` and `"demo":{"done":0,...}`.

**3. Console** (terminal 3; leave it running)

```bash
cd ui && npx vite preview        # the production build from make ui-build: http://localhost:4173
# or: cd ui && npm run dev       # dev server: http://localhost:5173
```

Open the URL in the browser at full screen (F11). The bottom bar should say **Engine connected**, **Simulated day 2027-01-01** and **Demo step 0/10**.

## Before the audience arrives

- [ ] Open the **Demo** screen (`#/demo`). It shows `0/10 run` and step 1 is highlighted.
- [ ] If anything has been run already, restart: press **R** twice within 2.5 s, or run `curl -s -XPOST localhost:8765/api/demo/0`.
- [ ] Click the expand icon (top right) for presenter mode.
- [ ] Look at the **Results** screen once: it opens on E1 with tabs E1 to E6 and Pilot. On E2, A and B read "1 run, pending at the timeout" (ADR-33) and C and D have 3 runs each. The Pilot tab shows the five pilot runs.

## The ten steps (presenter mode: → runs the next step, ← goes back, R R restarts, Esc exits)

Each step takes well under a second. Each step's panel shows the CLI commands and their real output, with a live view on the right.

| # | Title on screen | What the output must show | Live view |
|---|---|---|---|
| 1 | Two records for one student | `OK record_id 460482969600000000` and `OK record_id 460482969600000256`; history: 1 version, CGPA 9.2 | grid: one teal bar |
| 2 | A correction keeps history | `OK today 2027-03-10`, `OK 2 new version(s)`, history: 3 versions | grid: old version hatched, two new bars |
| 3 | What did we know, and when? | (v 2027-03-05, k 2027-03-06) → 9.2; (v 2027-03-05, k 2027-03-11) → 9.5 | grid |
| 4 | Erasure requested, postponed | `state POSTPONED`, two `RETENTION_ACTIVE` blockers (2027-06-30 and 2027-03-31), `recheck_day 2027-06-30`, one key file listed | stepper waits on step 2 (amber) |
| 5 | A legal hold | `OK hold_id …`, on 2027-07-01 still `POSTPONED` with `HOLD_ACTIVE SUBJECT hold …` | amber, hold blocker |
| 6 | Release: authorized and blocked | `state ACCESS_BLOCKED (paused: stop_after=block, run erase resume)` | stepper paused after "Access blocked" |
| 7 | Every read says ERASED | `ERASED: subject S000001 is being erased …` for both reads, `SUBJECT_ERASING` for the correction, the line `-- engine stopped; engine restarted (recovery from disk) --`, then ERASED again | red |
| 8 | The key is destroyed | `state CLEANUP_PENDING`; key directory: one key file at step 4, `(no key files)` now; read: `NOT_FOUND: unknown subject`; `token-status`: `ERASED … versions_erased 4` | key icon gone |
| 9 | Files cleaned and checked | first `SST_HITS hits 2`, then `state COMPLETED`, `CLEANUP_COMPLETED … hits 0`; the later `WAL_HITS hits 1` line has a note explaining it (the COMPLETED record itself holds the token, spec section 7) | stepper all teal, COMPLETED with a check |
| 10 | A tamper-evident log | `OK (12 events, chain and checkpoint match)`, `flipped one byte of the ACCESS_BLOCKED event (seq 7)`, then `HASH_MISMATCH at seq 7 (event edited)` with `(exit 1)` | chain strip |

Exit codes of 1 in steps 7, 8 and 10 are expected: they are the CLI's answers ERASED, SUBJECT_ERASING, NOT_FOUND and HASH_MISMATCH.

Timing note: step 6 authorizes the erasure, step 8 pauses the cleanup job and step 9 runs it. The bridge starts the engine with a 120 s cleanup deadline (ADR-30), so normal talking pauses are fine and step 10 always reports 12 events. If more than 120 s pass between steps 6 and 9, the engine logs DEADLINE_MISSED (the request still completes) and step 10 reports 13 events; the tampered event is still seq 7.

After step 10 you can also show:
- **Audit chain:** press Verify. The chain lights up to #6 and breaks red at #7, because step 10 really edited the log. Tamper demo works on a copy and never touches the real log.
- **Erasure:** the full stepper with every timestamp.
- **Results:** the experiment figures E1 to E6 (and the Pilot tab). Every figure is labelled "E<n> run, measured" (or "Pilot run, measured") with its subject count, configuration, seed and commit. The same figures as SVG files are in `docs/report/figures/`.

To run the demo again, press **R R** (or `curl -s -XPOST localhost:8765/api/demo/0`). This is required after step 10, because the real audit log is now edited on purpose. On 2026-11-20 the ten steps were run twice through the UI with a reset in between, and all 10 outputs were identical (`ui/scripts/review.sh`, screenshots in `docs/screens/p19/demo-run*-step*.png`).

## If something fails

| Symptom | What to do |
|---|---|
| Bottom bar says **Disconnected** or a "Lost the bridge" toast appears | Look at terminal 2. If the bridge stopped, start it again (same command). The console retries every 2 s and reconnects by itself. Then press **R R** to restart the demo on fresh directories. |
| Bridge start fails with "address already in use" | An old bridge is still running: `fuser -k 8765/tcp` (or close its terminal), then start it again. |
| `vite preview` fails with "port 4173 is in use" | `fuser -k 4173/tcp`, or use `npm run dev` (port 5173) instead. |
| A step shows a red toast "Step N failed" | Press **R R** to restart, then → through the steps again. They take a second in total. If it fails again, read the toast and terminal 2, and switch to the fallback. |
| `409 DEMO_ORDER` in a toast | The steps were run out of order (for example from two browser tabs). Press **R R**, keep one tab. |
| The page is blank or stale after a rebuild | Hard-reload (Ctrl+Shift+R). |
| Results says "No measured runs" | `results/E1` ... (or `results/pilot/`) is missing on this machine. This is expected on a fresh clone. Show the empty state and the SVG figures in `docs/report/figures/`, or run `scripts/pilot.sh 1000` (about 20 s) and press Reload on the Pilot tab. |
| psql: "connection refused" | `sudo systemctl start postgresql`, then `pg_isready`. |
| psql: `relation "run" does not exist` | You are not in schema `pilot`: use `PGOPTIONS='-c search_path=pilot'`, or reload it (see above). |
| Anything else, or no time to debug | **Fallback:** run `make demo` in a terminal. It runs the same ten steps with the same engine commands and prints every output, then checks the transcript against `tests/e2e/demo.expected`. Or play the recording (below). |

## Backup recording

`docs/recording/demo.webm` (72 s, 1440x900) shows the ten presenter steps from a clean start, with a 6 s pause on each step. Play: `xdg-open docs/recording/demo.webm` (or drag it into Firefox/Chrome, or `ffplay docs/recording/demo.webm`). Regenerate: `ui/scripts/record.sh` (starts its own bridge on 8765 and preview on 4173, so stop yours first; about 90 s).

## After the demo

Stop the bridge and preview with Ctrl+C in terminals 2 and 3. `bridge/work` holds only demo data, and the next bridge start empties it.
