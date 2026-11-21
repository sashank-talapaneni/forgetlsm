# STATUS
Phase: CORE FROZEN at 9197817 (2026-11-20). P8a (bridge), P8b (Prompt 17, 17b) and P8c (Prompt 18) and P8d (Prompt 19: Results screen, polish, ADR-28) and Prompt 19b (SQL/NoSQL material, README, clean checkout, demo checklist; ADR-29) done. Next: Prompt 20 (experiments; team decision when to run).
Standing working rules are in CLAUDE.md "Working rules".

## CORE FREEZE (2026-11-20, commit 9197817)
- From here on NOTHING under src/engine changes. If a UI or bridge need requires an engine change, stop and report it instead.
- Gate at the freeze: make test 265/265; make tsan 100 passed, 0 warnings; fresh clone `git clone . /tmp/fl && cd /tmp/fl && FL_JOBS=3 nice -n 10 scripts/ci.sh` PASS (bridge test skips there: no venv). make demo PASS against tests/e2e/demo.expected.

## Prompts 20-21: experiments, FINAL PLAN of 2026-11-21 01:05 (ADR-33; conditions ADR-32)
**Now: SCHEDULE FINISHED (ADR-33) on 2026-11-21: tier 1 at 14:29, 2(c) at 15:10, 2(a) at 15:25, 2(b) at 15:35** (nothing running). 86 of 86 planned distinct runs clean; every tier 1 cell 3 of 3; nothing censored in tier 1. 2(c): one A and one B run at E2 5%, both 0 of 500 erasures completed by T_max (600 s), shown as "1 run, pending at the timeout" (expected, ADR-33). The first B run (14:47) was disturbed (0.099 cores) and redone clean at 14:59. Superseded in total 54 (38 from 2026-11-20, 6 in the night run to 02:04, 9 in tier 1 on 2026-11-21, 1 in 2(c)). Paused by the user 12:15-12:19 (wifi outage; runner killed in its READY wait, no run active; logged). 2(a) DONE at 15:25: `python3 scripts/make_figures.py` wrote docs/report/figures/F1-F8.svg and docs/report/tables/{overhead,erasure}.md, sql_tables.txt from all 86 clean runs; the ADR-33 label "1 run, pending at the timeout" now also appears in the erasure table, both SQL views (analysis/experiment_views.sql), the F3/F8 notes and the Results screen (ui aggText; new vitest case). make test 266/266. 2(b) DONE: make test 266/266 (main tree); fresh clone of 793cb3d in the scratchpad (removed afterwards): venv and make ui-install OK, make test rc 0 in 727 s (266/266, including the RocksDB build), make demo PASS against tests/e2e/demo.expected, make ui-build OK, clone git status clean; docs/sql/outputs.txt and practice.md regenerated on schema pilot (ADR-29), byte-identical, the 2 ERROR lines are the deliberate constraint demonstrations; README.md (ADR range, experiments done, Results screen and make_figures) and docs/DEMO_CHECKLIST.md (Results screen opens on E1-E6, A/B label, fresh-clone note) brought up to date. Second tsan run skipped (ADR-33). Nothing else is planned; E4 at 100,000 subjects stays deferred.
- **Deferred (future work, not part of this submission; ADR-33 item 4):** E4 at 100,000 subjects, the former step 2(d). The code and plan entries stay: plan.json gives these 4 cells the status "deferred (future work, not part of this submission)" and 0 planned runs, and `--tier 2c` still runs the C/D cells if wanted later (hard stop default 2026-11-21 20:00, unchanged). The Results screen hides them and lists them as deferred, F8 has only 1,000 and 10,000 subjects on its axis with a deferral note, and the status table shows "deferred (future work)".
- **Cut (ADR-33):** every A/B erasure-burst cell except the single A and B runs at E2 5%, and the whole of the old tier 3. The A/B cells always end at the timeout, so they would add about 10 h and no new information. 26 status rows show "not run (cut, see ADR-33)". Manifest records already made are kept.
- **Final checks (b):** full make test, fresh-clone build with make demo and make ui-build, regenerate docs/sql/outputs.txt and practice.md, check README.md and DEMO_CHECKLIST.md. **The second tsan run is skipped** because nothing under src/engine changed since the gate it passed (user decision, ADR-33).
- A STOP at 01:05 logged "tier 1 finished" by mistake; tier 1 was not finished, and a STOP now logs only the stop.
- Command, the same for resuming (finished clean runs are skipped; an interrupted run is redone): `FL_JOBS=3 FL_BENCH=/home/sashank/forgetlsm-exp/build/src/bench/fl_bench setsid nohup python3 scripts/run_all.py --overlap off > results/run_all/console_main.out 2>&1 < /dev/null &`. Step 2(c) adds `--tier 2ab5` (one A and one B run at the E2 5% burst). `--tier 2c` (C/D at 100,000 subjects) is deferred, future work. Status table: `python3 scripts/exp_status.py`.
- Measured binary: frozen worktree /home/sashank/forgetlsm-exp at commit 08b406a. Log results/run_all/run_all.log; manifest results/run_all/manifest.jsonl; per-second CPU samples results/run_all/cpu/; catalogue schema `experiments` (clean runs only).
- **Conditions from 2026-11-21:** turbo off (no_turbo 1), physical cooling, platform profile "balanced". Before each run, the package must be below 60 C and the machine idle for 90 s: other programs under 0.05 core on average, counted as below. Heat abort after 15 continuous seconds above 85 C (the fixed check samples every second). Three heat stops of one run stop the schedule. Each manifest record now holds no_turbo, platform_profile, temp_start_c, temp_end_c, other_cpu_cores_active, active_phase_s and headline metrics. **Runs before 2026-11-21 did not record no_turbo, the profile, the temperatures or other-program CPU.**
- **Disturbance check:** each second, other programs = machine user+nice+system time minus fl_bench, minus kernel threads (they do fl_bench's I/O) and minus the runner itself (recorded separately). Averaged over the active phase: the whole run, or for A/B erasure cells only up to the end of the replay. Above 0.05 core, the run is disturbed: kept in the manifest as superseded, its files moved to results/superseded/, not loaded, and redone at the end of its tier (at most three tries, then left missing). Measured idle baseline at 00:15: 0.10 core, of which 0.044 was Claude Code while it ran a command, plus WhatsApp, Brave and the terminal. While a run is active, Claude Code stays silent (10-minute checks only), and the 90 s idle wait holds a run until the machine is quiet.
- **Superseded (none deleted; results/superseded/, manifest flags, removed from results/E*/ and the catalogue):** all 38 earlier runs. 35 started at or after 22:30 on 2026-11-20 (movie). The 3 A E1 runs, started 22:28-22:29, were also superseded so that every run shares turbo off and recorded conditions; otherwise the E1 overhead ratios would divide turbo-off B/C/D by a turbo-on A. The overlap test (22:43-23:15) also fell in the movie period; its decision (no overlap) stands and nothing depends on it.
- **Order (final plan, ADR-33).** Tier 1: the redo of the superseded runs first (E1 A, B, C, D; E2 C and D; E3 C deadline 1 s r1-r2), then the rest of E3 and E4 C/D below 100,000 subjects, then the redo of disturbed runs. Tier 2 steps (a)-(c) as above, each on the user's "go"; (d) deferred. Nothing else runs.
- **E5 and E6 and A/B (final plan):** they show C and D plus the single A and B 5% point (from step c) where it exists. The A/B erasure time is shown as "1 run, pending at the timeout", never a number. The E6 A/B cells at 1 and 16 versions are cut.
- Decision taken without asking (CLAUDE.md working rule 1): the user's tier 1 names "E4 at 1,000 subjects for C and D". E4's C/D cells at 1 and 16 versions per record (10,000 subjects) are also put in tier 1, because nothing is dropped and they are neither A/B nor 100,000-subject cells.
- Earlier history: the overlap test (rejected), the first schedule and the heat stop at 23:46 are in ADR-31 items 10-12 and run_all.log.

### Experiment status
Experiment status (2026-11-21 15:11): 86 of 86 planned distinct runs clean (ADR-33 plan); a cell shared by several experiments is listed under each. Medians over the clean runs.

| Experiment | Cell | Clean runs | read_current p95 | correct p95 | Managed-file latency | WA | Superseded |
|---|---|---|---|---|---|---|---|
| E1 | A_s10000_v4_f0_dl5_b1_c0 | 3 of 3 | 47 µs | 92 µs | no erasure | 15.58 | 4 |
| E1 | B_s10000_v4_f0_dl5_b1_c0 | 3 of 3 | 86 µs | 147 µs | no erasure | 15.62 | 4 |
| E1 | C_s10000_v4_f0_dl5_b1_c0 | 3 of 3 | 49 µs | 95 µs | no erasure | 15.67 | 3 |
| E1 | D_s10000_v4_f0_dl5_b1_c0 | 3 of 3 | 88 µs | 152 µs | no erasure | 15.58 | 4 |
| E2 | A_s10000_v4_f0p1_dl5_b1_c0 | not run (cut, see ADR-33) | — | — | — | — | 0 |
| E2 | B_s10000_v4_f0p1_dl5_b1_c0 | not run (cut, see ADR-33) | — | — | — | — | 0 |
| E2 | C_s10000_v4_f0p1_dl5_b1_c0 | 3 of 3 | 49 µs | 100 µs | 1.2 s | 21.08 | 4 |
| E2 | D_s10000_v4_f0p1_dl5_b1_c0 | 3 of 3 | 90 µs | 159 µs | 1.2 s | 22.58 | 3 |
| E2 | A_s10000_v4_f1_dl5_b1_c0 | not run (cut, see ADR-33) | — | — | — | — | 0 |
| E2 | B_s10000_v4_f1_dl5_b1_c0 | not run (cut, see ADR-33) | — | — | — | — | 0 |
| E2 | C_s10000_v4_f1_dl5_b1_c0 | 3 of 3 | 50 µs | 157 µs | 3.9 s | 34.59 | 5 |
| E2 | D_s10000_v4_f1_dl5_b1_c0 | 3 of 3 | 91 µs | 292 µs | 4.9 s | 39.41 | 3 |
| E2 | A_s10000_v4_f5_dl5_b1_c0 | 1 run | 63 µs | 618 µs | 1 run, pending at the timeout | 15.54 | 0 |
| E2 | B_s10000_v4_f5_dl5_b1_c0 | 1 run | 100 µs | 832 µs | 1 run, pending at the timeout | 15.54 | 1 |
| E2 | C_s10000_v4_f5_dl5_b1_c0 | 3 of 3 | 51 µs | 397 µs | 11.8 s | 80.03 | 4 |
| E2 | D_s10000_v4_f5_dl5_b1_c0 | 3 of 3 | 92 µs | 924 µs | 12.4 s | 84.57 | 3 |
| E2 | A_s10000_v4_f10_dl5_b1_c0 | not run (cut, see ADR-33) | — | — | — | — | 0 |
| E2 | B_s10000_v4_f10_dl5_b1_c0 | not run (cut, see ADR-33) | — | — | — | — | 0 |
| E2 | C_s10000_v4_f10_dl5_b1_c0 | 3 of 3 | 48 µs | 318 µs | 22.4 s | 139.12 | 3 |
| E2 | D_s10000_v4_f10_dl5_b1_c0 | 3 of 3 | 89 µs | 893 µs | 24.0 s | 152.62 | 3 |
| E3 | C_s10000_v4_f5_dl5_b1_c0 | 3 of 3 | 51 µs | 397 µs | 11.8 s | 80.03 | 4 |
| E3 | D_s10000_v4_f5_dl5_b1_c0 | 3 of 3 | 92 µs | 924 µs | 12.4 s | 84.57 | 3 |
| E3 | C_s10000_v4_f5_dl1_b1_c0 | 3 of 3 | 49 µs | 404 µs | 11.8 s | 80.45 | 2 |
| E3 | C_s10000_v4_f5_dl30_b1_c0 | 3 of 3 | 48 µs | 318 µs | 11.1 s | 82.13 | 2 |
| E3 | C_s10000_v4_f5_dl5_b2_c0 | 3 of 3 | 53 µs | 304 µs | 11.5 s | 123.43 | 1 |
| E3 | C_s10000_v4_f5_dl5_b4_c0 | 3 of 3 | 55 µs | 459 µs | 11.2 s | 146.93 | 1 |
| E3 | C_s10000_v4_f5_dl5_b1_c1 | 3 of 3 | 46 µs | 278 µs | 6.5 s | 47.80 | 0 |
| E3 | D_s10000_v4_f5_dl1_b1_c0 | 3 of 3 | 91 µs | 926 µs | 12.7 s | 84.29 | 0 |
| E3 | D_s10000_v4_f5_dl30_b1_c0 | 3 of 3 | 92 µs | 952 µs | 11.5 s | 84.48 | 0 |
| E3 | D_s10000_v4_f5_dl5_b2_c0 | 3 of 3 | 94 µs | 1.0 ms | 11.6 s | 134.84 | 0 |
| E3 | D_s10000_v4_f5_dl5_b4_c0 | 3 of 3 | 99 µs | 976 µs | 12.1 s | 154.09 | 0 |
| E3 | D_s10000_v4_f5_dl5_b1_c1 | 3 of 3 | 91 µs | 970 µs | 6.4 s | 44.29 | 2 |
| E4 | A_s10000_v4_f5_dl5_b1_c0 | 1 run | 63 µs | 618 µs | 1 run, pending at the timeout | 15.54 | 0 |
| E4 | B_s10000_v4_f5_dl5_b1_c0 | 1 run | 100 µs | 832 µs | 1 run, pending at the timeout | 15.54 | 1 |
| E4 | C_s10000_v4_f5_dl5_b1_c0 | 3 of 3 | 51 µs | 397 µs | 11.8 s | 80.03 | 4 |
| E4 | D_s10000_v4_f5_dl5_b1_c0 | 3 of 3 | 92 µs | 924 µs | 12.4 s | 84.57 | 3 |
| E4 | A_s1000_v4_f5_dl5_b1_c0 | not run (cut, see ADR-33) | — | — | — | — | 0 |
| E4 | A_s10000_v1_f5_dl5_b1_c0 | not run (cut, see ADR-33) | — | — | — | — | 0 |
| E4 | A_s10000_v16_f5_dl5_b1_c0 | not run (cut, see ADR-33) | — | — | — | — | 0 |
| E4 | B_s1000_v4_f5_dl5_b1_c0 | not run (cut, see ADR-33) | — | — | — | — | 0 |
| E4 | B_s10000_v1_f5_dl5_b1_c0 | not run (cut, see ADR-33) | — | — | — | — | 0 |
| E4 | B_s10000_v16_f5_dl5_b1_c0 | not run (cut, see ADR-33) | — | — | — | — | 0 |
| E4 | C_s1000_v4_f5_dl5_b1_c0 | 3 of 3 | 52 µs | 120 µs | 1.3 s | 38.74 | 2 |
| E4 | C_s10000_v1_f5_dl5_b1_c0 | 3 of 3 | 32 µs | 106 µs | 10.7 s | 125.40 | 0 |
| E4 | C_s10000_v16_f5_dl5_b1_c0 | 3 of 3 | 95 µs | 1.1 ms | 14.7 s | 53.21 | 0 |
| E4 | D_s1000_v4_f5_dl5_b1_c0 | 3 of 3 | 109 µs | 228 µs | 1.5 s | 44.50 | 0 |
| E4 | D_s10000_v1_f5_dl5_b1_c0 | 3 of 3 | 55 µs | 278 µs | 11.1 s | 133.00 | 0 |
| E4 | D_s10000_v16_f5_dl5_b1_c0 | 3 of 3 | 201 µs | 1.1 ms | 15.7 s | 54.02 | 0 |
| E4 | A_s100000_v4_f5_dl5_b1_c0 | deferred (future work) | — | — | — | — | 0 |
| E4 | B_s100000_v4_f5_dl5_b1_c0 | deferred (future work) | — | — | — | — | 0 |
| E4 | C_s100000_v4_f5_dl5_b1_c0 | deferred (future work) | — | — | — | — | 0 |
| E4 | D_s100000_v4_f5_dl5_b1_c0 | deferred (future work) | — | — | — | — | 0 |
| E5 | A_s10000_v4_f0_dl5_b1_c0 | 3 of 3 | 47 µs | 92 µs | no erasure | 15.58 | 4 |
| E5 | B_s10000_v4_f0_dl5_b1_c0 | 3 of 3 | 86 µs | 147 µs | no erasure | 15.62 | 4 |
| E5 | C_s10000_v4_f0_dl5_b1_c0 | 3 of 3 | 49 µs | 95 µs | no erasure | 15.67 | 3 |
| E5 | D_s10000_v4_f0_dl5_b1_c0 | 3 of 3 | 88 µs | 152 µs | no erasure | 15.58 | 4 |
| E5 | A_s10000_v4_f5_dl5_b1_c0 | 1 run | 63 µs | 618 µs | 1 run, pending at the timeout | 15.54 | 0 |
| E5 | B_s10000_v4_f5_dl5_b1_c0 | 1 run | 100 µs | 832 µs | 1 run, pending at the timeout | 15.54 | 1 |
| E5 | C_s10000_v4_f5_dl5_b1_c0 | 3 of 3 | 51 µs | 397 µs | 11.8 s | 80.03 | 4 |
| E5 | D_s10000_v4_f5_dl5_b1_c0 | 3 of 3 | 92 µs | 924 µs | 12.4 s | 84.57 | 3 |
| E6 | A_s10000_v4_f5_dl5_b1_c0 | 1 run | 63 µs | 618 µs | 1 run, pending at the timeout | 15.54 | 0 |
| E6 | B_s10000_v4_f5_dl5_b1_c0 | 1 run | 100 µs | 832 µs | 1 run, pending at the timeout | 15.54 | 1 |
| E6 | C_s10000_v4_f5_dl5_b1_c0 | 3 of 3 | 51 µs | 397 µs | 11.8 s | 80.03 | 4 |
| E6 | D_s10000_v4_f5_dl5_b1_c0 | 3 of 3 | 92 µs | 924 µs | 12.4 s | 84.57 | 3 |
| E6 | A_s10000_v1_f5_dl5_b1_c0 | not run (cut, see ADR-33) | — | — | — | — | 0 |
| E6 | A_s10000_v16_f5_dl5_b1_c0 | not run (cut, see ADR-33) | — | — | — | — | 0 |
| E6 | B_s10000_v1_f5_dl5_b1_c0 | not run (cut, see ADR-33) | — | — | — | — | 0 |
| E6 | B_s10000_v16_f5_dl5_b1_c0 | not run (cut, see ADR-33) | — | — | — | — | 0 |
| E6 | C_s10000_v1_f5_dl5_b1_c0 | 3 of 3 | 32 µs | 106 µs | 10.7 s | 125.40 | 0 |
| E6 | C_s10000_v16_f5_dl5_b1_c0 | 3 of 3 | 95 µs | 1.1 ms | 14.7 s | 53.21 | 0 |
| E6 | D_s10000_v1_f5_dl5_b1_c0 | 3 of 3 | 55 µs | 278 µs | 11.1 s | 133.00 | 0 |
| E6 | D_s10000_v16_f5_dl5_b1_c0 | 3 of 3 | 201 µs | 1.1 ms | 15.7 s | 54.02 | 0 |

## Prompt 20 pre-step: live-demo cleanup deadline (ADR-30, 2026-11-20)
- User chose the optional CLI flag: `--cleanup-deadline-s N` in src/cli/main.cpp (src/engine untouched, default 5 s unchanged). The bridge runs `session` with 120 s. Tests: bridge/tests/test_demo_deadline.py (3 tests: a 6 s pause gives 12 events and matches demo.expected; the 5 s control shows DEADLINE_MISSED) and 6 new checks in cli_e2e.sh. make test 266/266, make demo PASS. docs/recording/demo.webm re-recorded (12 events). Checklist, protocol.md and decisions.md updated.

## Prompt 20 pre-check (2026-11-20): two pilot oddities measured; both by design, no engine bug
(a) Request -> authorized median 10.6 s at 10,000 subjects vs 0.6 s at 1,000. Cause: queue wait in front of the single erasure worker (spec section 6: "One erasure worker thread then runs steps 2-5 for queued requests in request order ... the time from request to authorization therefore includes queue wait, which is why latency metrics start at t_authorized"). Evidence from the timelines: no request is authorized before the previous one is tombstoned (0 overlaps), worker service time (start -> tombstoned) median 43 ms at 10k, 50 ms at 1k; requests arrive every 19.0 ms at 10k (500 in 9.5 s) vs 85 ms at 1k, so utilisation is 2.49 vs 0.64 and the queue grows through the burst. A single-server queue replayed from the measured arrival and service times gives median waits of 10,642 ms (10k) and 609 ms (1k) against the measured 10,656 and 629 ms. Implication for E2/F-figures: report latency from t_authorized as the spec says; request -> authorized is queueing, not erasure work.
(b) Replay ~2x with encryption on (A->B 9.3 -> 17.8 s, C->D 10.4 -> 18.4 s of summed op time over 3 threads). Two measured parts:
  - First insert of each subject creates its key file: write, fsync, rename, fsync directory (spec D9, key_manager.cpp). Median 3,552 us for those 1,000 inserts vs 29 us for the 2,000 later inserts (13 us without encryption): +3.4 s.
  - Every read decrypts every stored version of the record before filtering on time (Store::ReadRecord). AesGcmCodec::Open costs 1.3 us per call with a cached key (microbenchmark, 200,000 calls, 39-byte payload); records hold a median 21 versions at the end of the run (117 records sampled from a kept D_1000 replay), so a read decrypts roughly 10-20 versions; reads measured +22 us each (30 -> 52 us), ~+4.2 s over 197,746 reads; corrections +20 us for the same reason.
  The key cache (4,096 keys) holds all 1,000 subjects, so no key-file reads happen. Not a correctness bug. A possible optimisation (decrypt only versions that pass the interval filter, whose bounds are stored unencrypted) is noted for the report; core frozen, not changed. perf was not usable (perf_event_paranoid=4 needs sudo), hence the microbenchmark.

## Prompt 19c step 4 (2026-11-20): `make test` 266/266 passed (92.7 s), CPU 60 °C.

## Prompt 19c step 3 (2026-11-20): demo backup recording
- docs/recording/demo.webm: 72 s, 1440x900, VP8, 6.9 MB; headless Chromium (Playwright recordVideo with its bundled ffmpeg in ui/.browsers, no system packages), ten presenter steps from a clean start (POST /api/demo/0), 6 s per step, no page errors. Regenerate: `ui/scripts/record.sh`.
- Found while checking it: with a pause over 5 s between steps 8 and 9 the cleanup job (paused at 8, run at 9) misses its 5 s real-time deadline, so the engine logs DEADLINE_MISSED (seq 12) before CLEANUP_COMPLETED (seq 13); the request still completes with 0 hits and step 10 says 13 events. Spec behaviour, not changed; documented in docs/DEMO_CHECKLIST.md (timing note). A live presenter will usually see 13.

## Prompt 19c step 2 (2026-11-20): home folder masked in generated outputs
- scripts/sql_run.py and scripts/nosql_ops.py replace the home folder (and any /home/<name>/) with /home/user/ in every output; docs/sql/outputs.txt, practice.md and docs/nosql/operations.md regenerated (operations.md also changes because tokens are random per run).

## Prompt 19c step 1 (2026-11-20): pilots rerun on commit 62263d6 (all post-ADR-23)
- Runs made on commit **62263d6** (clean tree, manifests git_dirty=false), seed 42, scripts/gen_traces.py (traces byte-identical to the old ones), one at a time, FL_JOBS=3, nice: `PILOT_CONFIGS="A B C D" scripts/pilot.sh 1000; scripts/pilot.sh 10000`.
- Old runs (D_1000, D_10000, *_before, from before/at ADR-23) moved to results/pilot_archive_2026-11-19/ (not deleted, not in git).
- Results (requests completed / replay s / write amplification incl. WAL / deepest level):
  A_1000 0/50, 4.8 s, 10.8, L1 | B_1000 0/50, 10.9 s, 10.8, L1 | C_1000 50/50, 5.5 s, 41.0, L2 | D_1000 50/50, 11.0 s, 44.7, L2 | D_10000 500/500, 53.3 s, 120.6, L2. All valid, 0 unexpected statuses, verify-log OK.
- Odd / worth discussing: (1) A and B complete 0 of 50 within the 600 s observe limit (all censored in CLEANUP_PENDING): background cleanup waits for RocksDB's own compactions, and after the replay nothing triggers one, so the file check never reaches 0 hits. This is the A/B vs C/D contrast E1 is meant to show, but "never" rather than "slower" means the A/B latency number is only a lower bound (600 s). (2) Encryption roughly doubles replay time (A->B 2.28x, C->D 1.98x), more than expected. (3) D_10000 WA 120.6 vs 44.7 at 1,000 subjects: 500 forced compactions over a larger tree. (4) D_10000 median eligibility 10.6 s (request -> authorized) vs 0.6 s at 1,000; cause not investigated yet (check before E2). (5) A/B write amplification identical (10.8) because no forced compaction ran.
- Catalogue schema pilot reloaded with the 5 runs (run_id 1-5); queries.sql Q4, Q5, Q10, Q11, Q12 and practice 12, 13, 18, 19 reworded for the new runs; outputs.txt and practice.md regenerated. Results screenshots refreshed (docs/screens/p19/round3-*, new round3-1440-results-A_1000.png showing a censored run).

## Prompt 19b part 2 (2026-11-20): README, clean-checkout check, demo checklist
- README.md rewritten: what ForgetLSM is, status, build, demo, tests, PostgreSQL, bridge, UI, benchmarks, repository map, limits.
- docs/DEMO_CHECKLIST.md: start PostgreSQL, bridge and UI; what each of the ten presenter steps must show; what to do when something fails (fallback: make demo).
- Clean checkout (fresh clone of 8efef98 in the scratchpad, removed afterwards): python venv OK; `make test` rc 0 in 562 s including the RocksDB source build (265 passed, `ui` skipped because ui/node_modules appears only with make ui-install / ui-build); `make demo` PASS; `make ui-build` OK; afterwards ctest demo, catalogue, bridge, ui 4/4 passed in the clone; git status clean. Nothing needed fixing.

## Prompt 19b part 3 (2026-11-20): catalogue constraints, SQL queries, NoSQL operations (ADR-29)
- analysis/schema.sql: 25 named constraints (DO block, added when missing); ctest catalogue checks 31 constraints and 17 rejected bad rows.
- docs/sql/queries.sql (12 queries) and docs/sql/outputs.txt (real outputs): `python3 scripts/sql_run.py queries`.
- docs/nosql/operations.md (8 CLI operations, real outputs, layout and SQL-vs-RocksDB comparison): `python3 scripts/nosql_ops.py` (template docs/nosql/operations.template.md).
- Practice answers re-verified after the constraints (unchanged outputs).

## Prompt 19b part 4 (2026-11-20): SQL practice set
- docs/sql/practice.md: 20 exercises (SELECT/WHERE to transactions), every answer run by `python3 scripts/sql_run.py practice` against schema `pilot` of database forgetlsm; output blocks are psql's real output (one deliberate CHECK violation in exercise 19).
- Data: `python3 analysis/load_catalogue.py --schema pilot --init --experiment PILOT results/pilot/D_1000 results/pilot/D_10000 results/pilot/D_1000_before results/pilot/D_10000_before` (4 runs, 1,100 timeline rows, 423 metrics).
- Try by hand: `PGOPTIONS='-c search_path=pilot' psql -d forgetlsm`

## Prompt 19 (P8d, 2026-11-20): Results screen, polish, demo reliability (ADR-28)
- Results screen (ui/src/screens/Results.tsx, lib/results.ts): runs table, run label on every figure, erasure timeline, step durations, latency percentiles, write amplification, LSM shape; empty state; tooltips; keyboard (focus audit 37 stops, 0 without a ring).
- Bridge: GET /api/results/{exp}/{run} (bridge/forgetlsm_bridge/results.py, bridge/tests/test_results_p19.py, docs/protocol.md); list adds label + written_at.
- Polish: Overview subjects row removed; Records preview labels larger; toasts bottom right above the terminal; chain strip opens at the newest event with an "older events" cue; wide tables scroll inside cards at 1280.
- Demo twice through the UI (ui/scripts/review.sh 1): 10/10 outputs identical; screenshots docs/screens/p19/.
- Tests: Vitest 100 (22 new), bridge pytest 48 (8 new), make test green.
- Try by hand: terminal 1 `cd bridge && .venv/bin/python -m forgetlsm_bridge`; terminal 2 `cd ui && npm run dev`; open http://localhost:5173/#/results

## Prompt 18 (P8c, 2026-11-20): Records, Erasure, Audit chain, Demo presenter (ADR-27)
- Screens: ui/src/screens/Records.tsx, Erasure.tsx, Audit.tsx, Demo.tsx; components Form, Stepper, ChainStrip; lib/validation.ts, lib/erasure.ts, lib/useSubject.ts.
- Bridge endpoints (bridge/tests/test_api_p18.py, docs/protocol.md): POST /api/records, POST /api/records/{id}/correct, PUT /api/records/{id}/retention, POST /api/holds, DELETE /api/holds/{id}, POST /api/erasure/{id}/resume, GET /api/token/{token}, GET /api/audit, POST /api/verify/tamper (copy only; real log sha256 unchanged, tested).
- Fixes: terminal is a slim one-line bar by default (` toggles, resizable, remembered); COMPLETED in teal with a check; single-record grid height capped; version labels kept clear of the as-of crosshair.
- Not possible without an engine change: GET /api/subjects (no session command lists subjects); the Overview keeps "not reported".
- Tests: Vitest 78, bridge pytest 40. Screenshots: docs/screens/ (42 PNGs), focus audit 0 without a ring.
- Try by hand: terminal 1 `cd bridge && .venv/bin/python -m forgetlsm_bridge`; terminal 2 `cd ui && npm run dev`; open http://localhost:5173/#/demo and press → ten times; then #/erasure and #/audit (Verify, Tamper demo).

## Next 3 steps (Prompt 19b)
1. Prompt 20 (docs/PROMPT_PLAN.md): run_all.sh, E1-E3, three runs per cell (long; team decides when; FL_JOBS=3, nice).
3. Reload the catalogue with the experiment runs and rerun `python3 scripts/sql_run.py queries` / `practice` (outputs will change).

## Prompt 17b (P8b, 2026-11-20): design pass (ADR-26)
- Design system ui/src/design/ (tokens, base components, theme); dark strata default, light toggle; lucide-react icons; fonts bundled (no external URLs in ui/dist).
- Engine terminal drawer (pinned, open by default, collapsible) doubles as the status bar; Overview screen (default route); Timeline tabs + "All records" wall, parallel as-of reads, truncation with tooltips, axis tooltip, motion with reduced-motion support, toasts, skeletons, empty states.
- Tests: Vitest 51 (25 original unchanged). Screenshots: docs/screens/1440-*.png, 1280-*.png; focus audit docs/screens/focus-audit.txt (0 without a ring).
- Not available: a subject count (no endpoint); the Overview says "not reported".
- Try by hand: as for Prompt 17, then open http://localhost:5173 (Overview) and use the theme toggle and the terminal chevron.

## Prompt 17 (P8b, 2026-11-20): console foundation + Timeline (ADR-25)
- ui/ (React 18, TypeScript, Vite; packages only in ui/): app shell (header, left navigation, status bar with simulated day and connection), Timeline screen (bitemporal grid per record, superseded versions hatched, half-open edges, as-of read through GET /api/query with engine-chosen highlight, red panel for ERASED / erased NOT_FOUND, amber banner for POSTPONED), placeholders for Records, Erasure, Audit chain, Results, Demo.
- Tests: 25 Vitest (as-of validation, geometry, grid drawing); ctest `ui` runs them plus the production build (skips without ui/node_modules). Deliberate failures: inclusive valid end -> 2 failed; no calendar check -> 4 failed.
- Bridge fix: uvicorn needed the websockets package for WS /api/events (ADR-24 item 8, test_live_server.py). No new endpoints; src/engine untouched.
- Screenshots: docs/screens/ (13 PNGs at 1280 wide) via `make ui-screens`. How to run: docs/ui.md.
- Try by hand: terminal 1 `cd bridge && .venv/bin/python -m forgetlsm_bridge`; terminal 2 `cd ui && npm run dev`; `curl -s -XPOST localhost:8765/api/demo/1; curl -s -XPOST localhost:8765/api/demo/2`; open http://localhost:5173

## Steps planned for Prompt 18 (done)
1. Records screen: validated forms (insert, correct, hold place/release, retention) with thin bridge endpoints + API tests + docs/protocol.md.
2. Erasure panel (seven steps, blockers, key, file-check hits) and the audit hash-chain strip.
3. Presenter mode (POST /api/demo/:n, Next/Restart/Exit, ArrowRight/Escape) and one Playwright run of the ten steps.

## Prompt 16 (P8a, 2026-11-20): FastAPI bridge (ADR-24)
- bridge/forgetlsm_bridge/: engine.py (drives `forgetlsm session --json`), demo.py (the ten steps, same lines as demo.sh), validate.py (field-named error messages), app.py (endpoints), __main__.py.
- Endpoints: GET /api/state, GET /api/query, POST /api/erasure, GET /api/erasure/{id}, DELETE /api/erasure/{id}, POST /api/verify, POST /api/demo/{n} (0 = restart), WS /api/events, GET /api/results/{experiment}. Documented in docs/protocol.md.
- bridge/tests/test_api.py: 17 tests against the real binary; the full demo through the API matches demo.expected. ctest `bridge` (skips without bridge/.venv).
- Setup: `python3 -m venv bridge/.venv && bridge/.venv/bin/pip install -r bridge/requirements.txt`
- Try by hand: `cd bridge && .venv/bin/python -m forgetlsm_bridge --port 8765` then `curl -s localhost:8765/api/state; curl -s -XPOST localhost:8765/api/demo/1`

## Steps planned for Prompt 17 (done)
1. ui/: React 18 + TypeScript + Vite, CSS tokens (strata palette, Plex fonts), API client + WebSocket hook, Vitest.
2. Timeline screen: valid time x, transaction time y, version rectangles, v/k pickers with validation, from GET /api/query.
3. Screenshots to docs/screens/ if a headless browser installs without sudo.

## Prompt 15 end (2026-11-19/20): ADR-23 decided and fixed
- Cause: other subjects' range deletions in fresh L0 files flushed after the job's compaction (hypotheses in ADR-23). Option (a): whole-file kForce compaction after a range-deletion hit (at most 4 rounds). Write amplification on the 1k pilot 32.93 -> 39.68 (+20.5 %).
- Regression ctest cleanup_burst: 10k subjects, 200 erasures at once, C and D: old 4/200, fixed 200/200.
- ADR-23 item 2: snapshot-count race in the file check (T13 flaked under load); fixed.
- Pilots (D): 1k 50/50 COMPLETED (wall 15 s); 10k 500/500 (wall 65 s); 100k not run (team decision).

## Prompt 15, second session (2026-11-19)
- Done: ADR-21 (step 9 shows the cleanup job's own 0-hit check, then inspect-files with the note; evaluation section 2 reworded); demo.expected locked (scripts/demo_check.sh masks token hex and "timing" lines; `make demo` and ctest demo pass); PostgreSQL catalogue, 6 tables (analysis/schema.sql, analysis/load_catalogue.py, ctest catalogue; ADR-22); scripts/pilot.sh; session turns on serve's pollers.
- STOPPED at the pilot: D at 10k subjects completes 1/500 erasures, because the file check over-reports range deletions (ADR-23). Options (a)/(b)/(c) are in ADR-23.
- Remaining after the decision: fix plus test, rerun the pilot (1k/10k/100k), make tsan, fresh-clone ci.sh, record the freeze; then Prompts 16-17.

## Prompt 15 so far (2026-11-19)
- Done: `forgetlsm session` (ADR-20), `cleanup pause|run`; scripts/demo.sh runs all ten steps in two engine sessions (restart at step 7) in about 0.4 s; `make demo` runs it. Steps 1-8 and 10 match evaluation section 2; step 4 lists both blockers (CGPA until 2027-06-30, advisory note until 2027-03-31; recheck_day 2027-06-30).
- Blocked:
  1. PostgreSQL: no binaries, no service. Installing needs sudo (`sudo apt install postgresql`), so the schema and loader wait.
  2. Demo step 9: after COMPLETED, inspect-files reports WAL_HITS 1 (the COMPLETED Q write holds the token). Spec section 7 says that is expected; evaluation section 2 expects 0. Options are in the report; demo.expected is not locked.
- Not started: demo.expected, scripts/demo_check.sh (masks token hex and "timing" lines), pilot runs (D at 1k/10k/100k subjects), run-all script, core freeze, tsan and the fresh-clone gate.
- Try by hand: `make demo`

## How Prompt 14 ended (2026-11-19)
- src/cli/commands.{h,cpp} (shared executor), src/cli/main.cpp (CLI + serve), docs/protocol.md, ADR-19.
- Engine additions (before the freeze): Store::describe_subject, StoreOptions.cleanup_start_paused (tests/describe_test.cpp).
- tests/e2e/cli_e2e.sh: every command, usage errors (exit 2), --json (ids as strings), sim clock persistence, the demo flow incl. --hold-cleanup and a tampered log, serve (10 lines).
- Deliberate failures: start-paused ignored -> Describe failed; serve id not echoed -> cli_e2e failed.
- Try by hand: `F="build/src/cli/forgetlsm --db /tmp/d/db --keys /tmp/d/keys --log /tmp/d/log --clock sim"; $F insert --ext S000001 --valid-from 2027-01-01 --retention-until 2027-06-30 --payload '{"v":9.2}'; $F describe S000001`

## How Prompt 13 ended (2026-11-19)
- ADR-17: the snapshot check counts only snapshots older than the block commit (T13 steady-reads test); demo step 4 must list every blocker (PROMPT_PLAN Prompt 15 note); corrections inherit the record's canary; T17 (A-D).
- ADR-18: Store::StatisticsJson, erasure milestones (steady_clock), logical bytes; fl_bench (latency.csv, erasure_timeline.csv, statistics.json, summary.json, manifest.json; poller on); scripts/gen_traces.py (presets default/small); tests/e2e/fl_bench_small.sh replays a small trace in A-D.
- cli_smoke's P0 placeholder check ("fl_bench not implemented") now checks fl_bench's real error for a missing trace.
- Deliberate failures (restored): old snapshot rule -> T13 steady-reads failed; R range kept -> T17 failed; correct not counted -> Stats failed; no request ids -> fl_bench_small failed.
- tsan: two more RocksDB-internal suppressions (DBImpl::PurgeObsoleteFiles, PosixRandomAccessFile destructor), reasons in tests/tsan.supp.
- Gate 3: make test 258/258; make tsan 98 passed, 0 warnings (twice); `git clone . /tmp/fl && cd /tmp/fl && FL_JOBS=3 scripts/ci.sh` on 4621544 -> PASS 258/258. CPU 59 C.
- Try by hand: `python3 scripts/gen_traces.py --preset small --out /tmp/t.jsonl && build/src/bench/fl_bench --trace /tmp/t.jsonl --config D --out /tmp/runD --threads 3 && cat /tmp/runD/summary.json`

## Next 3 steps (P7a)
1. All CLI commands of spec section 10 on the Store (with --json), serve loop with the recheck and file-check pollers on.
2. docs/protocol.md (one JSON object per line).
3. CLI e2e tests.

## How Prompt 12 ended (2026-11-19)
- cleanup.cpp: PollFileChecks + PollerLoop (StoreOptions.filecheck_poll_ms, opt-in), inspect_files. Failed A/B polls count no attempt. Replayer runs inspect_files. ADR-16.
- tests/filecheck_test.cpp (8): T11 A-D (A/B complete after ~462k ops of traffic, ~10 s each; zero fingerprint hits in every file), T12 x2, T13, checkpoint directory, inspect_files, real-time poller.
- Deliberate failures (restored): no WAL scan -> T12.BackgroundPoll failed; no SST hits -> FileCheck.InspectFiles failed.
- Gate checks: make test 253/253; make tsan 95 passed, 0 warnings (fixed a test-only race: the injected clock in an audit test is now atomic); `git clone . /tmp/fl && cd /tmp/fl && FL_JOBS=3 scripts/ci.sh` on fb7cfa6 -> PASS 253/253. CPU 59 C.
- Open questions: SNAPSHOT_OPEN starvation under continuous reads (ADR-14 item 5); demo step 4 text vs spec section 5 (since Prompt 7).

## How Prompt 11 ended (2026-11-19)
- src/engine/audit.{h,cpp}: JSON lines + SHA-256 chain, checkpoint, VerifyLog (5 reasons + first bad seq), AuditLog::Open continues the chain. Store: StoreOptions.log_dir, Emit in steps 1-7, cancel, holds, retention; RecoverAuditEvents (recovered=true); verify_log(). Replayer runs verify_log. ADR-15.
- tests/audit_test.cpp (8): events + details per step, no identifiers in the log, cancel/skip/check-failed/deadline-missed, crash rule, log dir check, known-answer hash, T14 (10 tamper cases), restart chain. T8: 14 points x 2 = 28 SIGKILL runs, log verifies with every event type. T15 erasure trace includes verify_log.
- Deliberate failures (restored): hash without prev_hash -> only after adding the known-answer test did it fail (Audit.HashFollowsSpecSectionEightByteForByte); recovery off -> Audit.MissingEvent + T8 failed.

## Next 3 steps (Prompt 12, P6a)
1. Tests first: T11 (independent fingerprint scan after COMPLETED, A-D), T12 (skipped compaction -> SST_HITS/WAL_HITS, CLEANUP_PENDING, CHECK_FAILED), T13 (snapshot held -> SNAPSHOT_OPEN, passes after release).
2. A/B poller (file check once per second; opt-in real-time; deterministic under SimClock), inspect_files.
3. make test, make tsan, fresh-clone ci.sh; STATUS; push.

## How Prompt 10 ended (2026-11-19)
- src/engine/cleanup.cpp: EDF queue, B threads, flush all CFs + CompactRange kForce per range, coalescing (window 5 s, 128 MiB), purge after compaction, step 7 COMPLETED / attempt + NEEDS_ATTENTION / retry 1 s; recovery requeues CLEANUP_PENDING (external ID unknown). CleanupStats, SetCleanupPaused, last_file_check. WaitForErasureIdle also waits for cleanup.
- src/engine/filecheck.{h,cpp}: preconditions, SST raw scan (+ conservative range-deletion rule), WAL byte scan. ADR-14.
- tests/cleanup_test.cpp (7): T19 (C, D x B=1, 2), T20 x2, deadline miss, failed check -> NEEDS_ATTENTION -> completes, recovery, background runs no job. T8 now 13 points x 2 = 26 SIGKILL runs to COMPLETED. P3b/P4b tests rest at COMPLETED for C/D, CLEANUP_PENDING for A/B (poller = Prompt 12).
- Fixed a load-dependent flake in ErasureCheck.ConcurrentReadsAndWritesNeverSeeAHalfState (loops now run until 5 ops after the block; same assertions).
- Deliberate failures (restored): FIFO queue -> T19, T20 failed; no size limit -> T20 failed; check always passes -> Cleanup.FailedCheck + T19 failed.
- TSan: two more RocksDB-internal suppressions (Arena::~Arena, Version::Unref; uninstrumented refcounting, explained in tests/tsan.supp).
- Open question: SNAPSHOT_OPEN under continuous reads may starve completion (ADR-14 item 5).

## Next 3 steps (Prompt 11, P5b)
1. Tests first: verify-log on untouched log and the five tamper cases (T14), checkpoint mismatch, events per step.
2. src/engine/audit.{h,cpp}: JSON lines + SHA-256 chain, checkpoint file, verify_log; wire events into steps 1-7 (+ DEADLINE_MISSED, CLEANUP_CHECK_FAILED, recovered=true).
3. Restart floor for new commit types; make test; STATUS; push.

## How Prompt 9 ended (2026-11-19) — Gate 2
- Steps 4-5 (src/engine/erasure.cpp): key removal (or skip in A/C) -> KEY_REMOVED; tombstone batch (DeleteRange versions/V/R/H, delete E and S, M marker, Q CLEANUP_PENDING, X). status_by_token; TokenOf; recovery of steps 1-5. ADR-13.
- Replayer runs every spec section 3 op except verify_log/inspect_files; deterministic mode waits for erasure idle; T15.ErasureTraceReplaysIdenticallyWithRequestStates.
- tests/erasure_keys_test.cpp: T5Keys, T6Keys, T21Keys, T7 (A-D, restarts), T8 (11 failpoints x encrypt on/off = 22 SIGKILL runs via tests/erasure_crash_child.cpp), T9 (FL_JOBS writers), T10 (B, D), ConfigsAC, T18, Step5 (A-D raw dump). RestartFloor covers key_removed and tombstone.
- Deliberate failures (restored): step 5 keeps E -> T7/T21Keys failed; step 4 keeps the key -> T5Keys/T8/T10/T18/T21Keys failed; replayer without idle wait -> T15 erasure failed.
- Gate 2: make test 231/231; make tsan 73 tests passed; fresh clone of 726e05e: `git clone . /tmp/fl && cd /tmp/fl && FL_JOBS=3 scripts/ci.sh` -> PASS 231/231. CPU 61 C.
- Rest state is CLEANUP_PENDING until Prompt 10; T8 steps 6-7 and T21 COMPLETED come with cleanup + file check.

## Next 3 steps (Prompt 10, P5a)
1. Tests first: EDF order, budget B, deadline miss logged, coalescing flag, flush + CompactRange kForce (T19, T20).
2. Cleanup scheduler threads (count follows FL_JOBS), CLEANUP_PENDING -> COMPLETED (file check stub until Prompt 12, ADR).
3. make test, make tsan (concurrency changed), STATUS, push.

## How Prompt 8 ended (2026-11-19)
- ADR-12: AAD bytes, key creation at first insert (before the batch; orphan on failure), 0600/0700, LRU 4,096 zeroed on eviction, errors, StoreOptions.encrypt/keys_dir/cleanup.
- src/engine/key_manager.{h,cpp}, src/engine/aes_gcm_codec.{h,cpp}; Store builds them when encrypt=on; step 3 drops the key from the cache.
- tests/key_manager_test.cpp (9): key file, LRU, removal zeroes (hard-link check) then unlinks, codec round trip / tamper / AAD / removed key (T10 parts), encrypted store at rest + restart, encrypted vs plaintext store on generated ops.
- Deliberate failure: AAD without version_id -> Codec.TamperingOrWrongAssociatedDataFails failed. Restored.

## How Prompt 7 ended (2026-11-19)
- ADR-11 (team answers): Q bytes (108 + 22 per blocker; per-state T timestamps, updated_at, real-time deadline, flags stop_after/needs_attention); CANCELLED = state 8 (Q only); resume_erasure clears stop_after, idempotent; recheck timer notify-driven, opt-in real-time poll, immediate recheck of POSTPONED on open.
- src/engine/erasure.cpp: request_erasure (step 1), cancel_erasure, resume_erasure, erasure_status, ListErasureRequests, advance_clock, NotifyClockChanged, WaitForErasureIdle; worker thread (steps 2-3 in request order, error -> last_error + retry after step_retry_ms; FailpointThrow = simulated crash stops the worker); recheck timer thread; recovery on Open (AUTHORIZED -> step 3 before Open returns). Failpoints erasure.step{1,2,3}.{before,after}_write.
- Store: NoteOperation in every op; recheck triggers in insert (existing subject), set_retention, release_hold; EligibilityLocked factored out; ScanMaxTxTime covers Q (request_id, all timestamps, updated_at). TestOnlyWriteBlockedEntry kept for the P3a tests. Status code NOT_CANCELLABLE.
- Tests: tests/erasure_test.cpp (17: steps 1-3, T5 x4, T6 through request_erasure, T16, Recheck x2, Cancel x2, T21, Demo steps 4-7, crash in each step (8 cases), error retry, concurrency x2), value codec Q x2, RestartFloor.CoversEveryErasureCommit.
- Deliberate failures (done, restored): no X write in step 3 -> 8 tests failed; Q reason not persisted -> 9 failed; floor scan skipping Q -> 2 failed.
- TSan: 64 tests clean; one more RocksDB-internal suppression (Arena::AllocateNewBlock, tests/tsan.supp explains).
- Docs mismatch found: demo step 4 text names only the CGPA record, but on 2027-03-15 the advisory note (retention_until 2027-03-31) is also in retention; spec section 5 lists every blocker, so the engine stores both (recheck_day 2027-06-30 either way). The team should fix the Evaluation demo text or the dataset.
- Not done (later prompts): steps 4-7, key file parts of T5/T6/T21, T21 "reaches COMPLETED", audit events, replayer ops for erasure (T15 request states), CLI.

## Next 3 steps (Prompt 8, P4a)
1. Key Manager tests first: key store dir, AES-256-GCM codec, cache, removal (D9).
2. Wire the key cache drop into step 3; key-file parts of T5, T6, T21.
3. Extend the restart floor test with any new commit type.

## Gate 1 (2026-11-19)
- T1 differential, seeds 1-60 x 10,000 ops (ADR-7): PASSED (Prompt 3; "Full T1 progress" below).
- T2 worked example on the store: PASSED (StoreTest.T2*, Replayer.WorkedExampleTraceReproducesSpecSection4).
- T3 invariants: PASSED on the model (50 seeds x 2,000 ops) and on the store (StoreT3, 6 seeds x 1,500 ops, I1-I4 after every op).
- T4 atomic commit: PASSED, all 200 SIGKILL runs (scripts/t4_batches.sh, 10 batches of 20, about 2 s each; "Full T4 progress" below). The 20-run short profile runs in `make test`.
- T15 determinism: PASSED (T15.SameTraceSameSeedReplaysIdentically: 1,872-line trace replayed twice, every output and the final state identical).
- make test 171/171. Fresh-clone gate on 063b9b0: `git clone . /tmp/fl && cd /tmp/fl && FL_JOBS=3 scripts/ci.sh` -> PASS, 171/171 tests.

## How Prompt 6 ended (2026-11-19)
- ADR-10 (team answers): T5/T6 split (eligibility now, request_erasure parts in Prompt 7, key file in P4); H value 25 bytes and X value 9 bytes, request state codes 1-7; set_retention draws a T that is not stored; hold edge cases (hold_id = T, NOT_FOUND rules, release_hold allowed on a blocked subject, found by scanning H keys).
- src/engine/value_codec: HoldValue, BlockedValue, HoldScope, RequestState. src/engine/policy.{h,cpp}: pure EvaluateEligibility(today, records, holds) with every reason and recheck_day / recheck_on_hold_release.
- Store: set_retention, place_hold, release_hold, EvaluateEligibility(external_id) (exclusive lock, writes nothing), check_subject_state reads the X entry (reads ERASED, writes SUBJECT_ERASING) under the shared/exclusive subject lock; TestOnlyWriteBlockedEntry (compiled only with FL_FAILPOINTS) stands in for step 3. DumpAll shows holds and the X entry. ScanMaxTxTime covers H (hold_id, placed_at, released_at) and X (request_id).
- Tests: tests/policy_test.cpp (6), tests/policy_store_test.cpp (11: Retention, Holds, T6 x2 incl. byte-identical raw dump of every CF, T5Eligibility x2, ErasureCheck x3 incl. restart and FL_JOBS-thread race), value codec H/X (2), RestartFloor +2.
- Deliberate failures (done, restored): (1) X check skipped in the read path -> 3 ErasureCheck tests failed (race: "400 reads ok, 0 ERASED"); (2) whole-subject rule reduced to the first record -> 3 Eligibility tests failed but the store T6 did not, so T6.WholeSubjectRuleHoldsWhicheverRecordIsInRetention was added and fails under that break too.
- make tsan (ErasureCheck, T5Eligibility, T6, Holds, Retention, RestartFloor, Concurrency): 21 tests, 0 warnings.

## How Prompt 5 ended (2026-11-19)
- ADR-9 (team answers): floor restored by a scan on open; T15 in a deterministic replay mode; own JSON parser; payload filler/canary fixed now.
- Transaction-time floor: Store::Open calls ScanMaxTxTime() (versions tx_start / finite tx_end, S created_tx) and TxTimeSource::raise_floor(). tests/restart_floor_test.cpp (EXTEND it in every later phase with each new commit type). The P2b TODO is gone.
- T4: tests/crash_child.cpp (child: generated ops, acks via write(2)), tests/crash_test.cpp (parent: kill by timer 0-45 ms or by self-SIGKILL at the N-th hit of one of the six commit failpoints; reopen = real restart; I1-I4; store must equal the model after exactly the acked ops or one more; post-restart T above the stored max). Seed = run number; a failure prints `T4_RUNS=r-r` to reproduce. 200/200: all killed (58 by timer, 142 by failpoint); in-flight op present in 58, absent in 142.
- Deliberate-failure check (done, restored): S counts written in a second DB::Write after the first -> 3 of 20 runs failed ("I4: version_count 314 but 317 versions stored"), including one timer kill.
- Replayer: src/bench/replayer.{h,cpp} (library forgetlsm_replay): strict trace parser (every docs/trace-schema.md rule, "trace line N: reason"; ops of later phases rejected as "not implemented yet"), payloads per ADR-9 item 4, phases in order with a barrier, per-thread closed loop or deterministic mode, steady_clock latency per op, WriteLatencyCsv. src/engine/json.{h,cpp}. tests/trace_gen.h (seeded test trace generator), tests/data/worked_example.jsonl, tests/replay_driver.cpp (forgetlsm_replay_driver).
- TSan: make tsan clean again (22 tests incl. multi-threaded replay); the TSan build itself now runs under setarch -R (gtest discovery runs the binary at build time).

## How Prompt 4 ended (2026-11-19)
- Store::write_mu_ replaced by LockManager (src/engine/lock_manager.{h,cpp}): 1,024 subject stripes (shared_mutex, by token), 1,024 external-ID stripes (mutex, by external ID, insert only), one commit mutex around draw T + build batch + Write. Lock order external-ID -> subject -> commit, checked at run time (abort on violation). Reads take the subject stripe shared and read under a snapshot taken while holding it (spec section 9; the team chose the spec over the prompt's "lock-free reads"). ADR-8.
- Failpoints (src/engine/failpoint.{h,cpp}): CMake option FL_FAILPOINTS (ON by default, OFF for CMAKE_BUILD_TYPE=Release); actions error / throw / pause / callback; six points insert|correct x before_build|after_build|after_write, documented in failpoint.h.
- New tests: store_t3_test (T3 on the store, 6 seeds x 1,500 ops, I1-I4 after every op), concurrency_test (different subjects, one subject, shared subjects, concurrent first inserts of one external ID; checked against a sequential model replay in commit order, T increasing in commit order, I1-I4), failpoint_test (framework; in-process T4: before_build/after_build leave nothing, after_write leaves the commit entirely present, exceptions release locks; pauses show which locks are held), lock_manager_test (stripes, lock-order death tests). make test: 154/154.
- Deliberate-failure checks (done, then restored): no subject lock in correct -> same-subject and shared-subject tests fail (overlapping believed versions in reads, replay differs), 3/3 runs; T drawn outside the commit mutex -> "transaction times not increasing in commit order", 3/3; no external-ID stripe -> concurrent first inserts give record_count 1 instead of 3, 3/3.
- ThreadSanitizer: `make tsan` (build-tsan/, our code + gtest instrumented; pinned RocksDB is not). 33 tests, 0 reports, with two suppressions for RocksDB-internal write sites (tests/tsan.supp explains; matched 131 + 1 times). Before suppressing, all 15 reports were writes by RocksDB to its own memory (memtable arena, SST index reader).
- FL_JOBS default is now 3 everywhere (Makefile, ci.sh, fetch_rocksdb.sh, test threads); `make test` runs under nice -n 10.
- Fresh-clone gate 2026-11-19 on 651fd36: `git clone . /tmp/fl && cd /tmp/fl && FL_JOBS=3 scripts/ci.sh` -> PASS, 154/154 tests.

## Done
- P0: pins, CMake, keys, Status/Result, Makefile, ci.sh, README, trace schema.
- P1a: Clock/SimClock/RealClock/TxTimeSource, ReferenceModel, invariants I1-I4, opgen, T2/T3 on the model.
- P1b:
  - src/engine/db.{h,cpp}: Db wrapper, four CFs (+ unused default), pinned_options() (one function, a comment per option), DescribePinnedOptions(), Statistics() ticker map, reopen.
  - src/engine/value_codec.{h,cpp}: versions/S/R values (ADR-6). src/engine/payload_codec.h: PayloadCodec + PlaintextCodec (Prompt 8 adds AES-GCM).
  - src/engine/store.{h,cpp}: Store::insert_record, correct (spec §4 in one WriteBatch), read_current/valid_at/known_at/bitemporal/history under a snapshot, DumpAll. (Prompt 4 replaced the global write mutex with LockManager.) check_subject_state() returns OK; it is called in every read and write (P3 fills it in).
  - src/engine/bitemporal.h: Version type shared by the model and the store.
  - StoreInvariantChecker (invariants.h): I1-I4 on what the store holds, read back.
  - Tests: db_test, value_codec_test, store_test (T2 read back from RocksDB, 10 shapes and the error cases vs the model, reopen, counts, every key/value decodes, checker tamper test), differential_test (T1).
  - T1 fast profile in `make test`: seeds 1-10 x 2,000 ops, ~13 s. Full profile `make t1-full`: seeds 1-60 x 10,000 ops (reduced from 1-100, ADR-7): all 60 passed.
  - Deliberate-failure check: a store that skips the tx_end rewrite, and one with a wrong left-remainder end, both failed all 10 fast seeds at op 4. Restored afterwards.
  - Prompt 3 end: full T1 reduced to seeds 1-60 by team decision (ADR-7; deviates from docs/evaluation.md T1, which the team updates itself); all 60 passed; fresh-clone gate passed on 53a3fbf.
- P3a (Prompt 6): see "How Prompt 6 ended" above. Files: src/engine/policy.{h,cpp}, value_codec.{h,cpp} (H, X), store.{h,cpp}, tests/{policy_test,policy_store_test}.cpp, tests/value_codec_test.cpp, tests/restart_floor_test.cpp, docs/decisions.md (ADR-10).
- P2b (Prompt 5): see "How Prompt 5 ended" above. Files: src/engine/json.{h,cpp}, src/bench/replayer.{h,cpp}, store.{h,cpp} (ScanMaxTxTime), clock.{h,cpp} (raise_floor), tests/{crash_child,crash_test,replayer_test,restart_floor_test,json_test,replay_driver}.cpp, tests/{crash_ops,trace_gen}.h, tests/data/worked_example.jsonl, scripts/t4_batches.sh.
- P2a (Prompt 4): see "How Prompt 4 ended" above. Files: src/engine/lock_manager.{h,cpp}, src/engine/failpoint.{h,cpp}, store.{h,cpp} (CorrectLocked, locks, failpoints), tests/{store_t3,concurrency,failpoint,lock_manager}_test.cpp, tests/state_text.h, tests/test_util.h (FlJobs), tests/tsan.supp.

## After Prompt 6: next 3 steps (Prompt 7, P3b; wait for the user first)
1. Failing tests T16, T21 and T5/T6 through request_erasure; Q value bytes (needs an ADR like ADR-10 item 2) and request_id = T.
2. request_erasure (step 1), the erasure worker running steps 2-3 (eligibility + X entry + Q state in one exclusive-lock batch, replacing TestOnlyWriteBlockedEntry in tests), postponement with stored reason, recheck triggers and automatic authorization, --stop-after block / resume (ADR-1), recovery of steps 1-3 on open.
3. Extend ScanMaxTxTime + tests/restart_floor_test.cpp with Q (request_id, authorized_at, ...), and the replayer with set_retention, place_hold, release_hold, request_erasure, cancel_erasure, erasure_status.

## Decisions made (not in spec)
- ADR-2 key bytes, ADR-3 trace args, ADR-4 OpenSSL pin, ADR-5 model details, ADR-6 value bytes / shared 64 MiB block cache / level_compaction_dynamic_level_bytes=false / T1 query set, ADR-7 T1 full profile = seeds 1-60.
- Store error messages are the same strings as the model's, so the differential test compares full Status values (code and message).
- The default column family exists (RocksDB requires it) and stays empty.
- Inserts and corrections use WriteOptions.sync=false (protocol: ordinary writes); durable_write (sync=true) is ready for erasure state writes.
- The TxTimeSource is owned by the caller and kept across a store reopen. Store::Open raises it above every stored transaction time (ADR-9 item 1, Prompt 5), so a real restart keeps D3.
- A git remote exists (origin, GitHub); `git push` works.
- ADR-8 locking: reads shared on the subject stripe (spec section 9), external-ID stripes for first inserts, lock order external-ID -> subject -> commit, commit mutex covers T + build + Write, token re-resolved under the lock (retry <= 8), failpoints ON except Release builds, test threads = FL_JOBS (default 3), concurrency tests max(2, FL_JOBS).
- ADR-10: see "How Prompt 6 ended". Eligibility reasons are ordered retention (by record_id) then holds (by hold_id); recheck_day is empty while a hold is active (my reading of spec section 5).
- check_subject_state treats every X entry as blocking whatever state it carries (the X entry is written at ACCESS_BLOCKED and kept permanently).
- ADR-9: restart floor by scan (no new key), T15 deterministic mode, own JSON parser, payload filler and canary fixed (src/bench/replayer.cpp BuildPayload).
- The trace schema lists `canary` only for insert_record; the replayer follows it strictly (correct rejects `canary`). Spec section 11 says test subjects carry the canary in every payload: P6b must decide how corrections of canary subjects get it (open point, not blocking).
- TSan runs with tests/tsan.supp (two RocksDB-internal write sites) because the pinned RocksDB is not instrumented.
- Build/test parallelism is capped: FL_JOBS (default 3 since Prompt 4; before that min(6, nproc)) is passed to the RocksDB build, make/ninja and `ctest -j`; `make t1-full` runs under `nice -n 10`. Reason: the laptop shuts down from heat at 22 threads. The T1 test itself also obeys FL_JOBS (before d5ce37b it used all 22 threads). Never use bare `--parallel`/`$(nproc)`. The session's 3-CPU quota is deliberate (user's choice): use FL_JOBS=3 for long runs.
- RocksDB's CMake uses ccache automatically when it is installed; that is why a fresh-clone RocksDB build can take seconds.

## Open questions
- Demo step 4 text vs spec section 5 (see How Prompt 7 ended).

## Commands
- `make test`: everything except the full T1 profile (~80 s with 3 jobs, under nice -n 10). `FL_JOBS=N` changes the job count everywhere.
- `make t4-full` / `T4_RUNS=1-20 make t4-full`: full T4 crash profile; `FL_JOBS=3 BATCH=20 scripts/t4_batches.sh > /tmp/t4-batches.log 2>&1` runs it in resumable batches (MAX_BATCHES=N to stop early).
- `build/tests/forgetlsm_tests --gtest_filter='CrashT4*:T15*:Replayer*:RestartFloor*:Json*'`: the Prompt 5 tests
- `build/tests/forgetlsm_replay_driver tests/data/worked_example.jsonl /tmp/we-db --deterministic --outputs`: replay a trace by hand
- `build/tests/forgetlsm_tests --gtest_filter='ErasureRequest*:T5.*:T6.Through*:T16*:T21*:Recheck*:Cancel*:Demo*:ErasureCrash*:ErasureConcurrency*:RestartFloor*'`: the Prompt 7 tests
- `build/tests/forgetlsm_tests --gtest_filter='Eligibility*:Retention*:Holds*:T6*:T5Eligibility*:ErasureCheck*:RestartFloor*'`: the Prompt 6 tests
- `make tsan`: ThreadSanitizer build (build-tsan/) + store/lock/concurrency/failpoint tests (~1 min of tests after the build).
- `build/tests/forgetlsm_tests --gtest_filter='Concurrency*:StoreFailpoint*:PauseTest*:StoreT3*:LockManager*:LockOrder*'`: the Prompt 4 tests
- `make t1-full`: full T1 differential profile in one go; `T1_SEEDS=1-3 make t1-full` runs one batch
- `FL_JOBS=3 BATCH=3 nohup scripts/t1_batches.sh > /tmp/t1-batches.log 2>&1 &`: full T1 (seeds 1-60) in resumable 3-seed batches, commit+push after each; pauses when unplugged or CPU > 90 C (HOT_C/COOL_C override). old logs: /tmp/t1-batches-3threads.log (seeds 4-24), /tmp/t1-batches-6threads.log (25-36)
- `build/tests/forgetlsm_tests --gtest_filter='StoreTest.T2*'`: T2 table read back from RocksDB
- `build/tests/forgetlsm_tests --gtest_filter='Db.DescribesPinnedOptions'`: prints the pinned RocksDB options
- `build/tests/forgetlsm_tests --gtest_filter='Differential.*'`: fast T1 profile
- `scripts/ci.sh`; fresh-clone gate: `git clone . /tmp/fl && cd /tmp/fl && scripts/ci.sh`

## Full T1 progress (seeds 1-60 x 10,000 ops, reduced from 1-100 by ADR-7; one line per batch, appended by scripts/t1_batches.sh)
- seeds 1-3: PASSED in 372 s, FL_JOBS=3, 2026-11-18. T1 full profile: seeds 1-3 x 10000 ops, 0 seeds failed; 300 checks, 48981295 compared queries, 83 reopens, 51757 versions at the end; 371.7 s on 3 threads
- seeds 4-6: PASSED in 366 s, FL_JOBS=3, 2026-11-18. T1 full profile: seeds 4-6 x 10000 ops, 0 seeds failed; 300 checks, 48882788 compared queries, 82 reopens, 51645 versions at the end; 366.6 s on 3 threads
- seeds 7-9: PASSED in 380 s, FL_JOBS=3, 2026-11-18. T1 full profile: seeds 7-9 x 10000 ops, 0 seeds failed; 300 checks, 48849514 compared queries, 82 reopens, 51560 versions at the end; 379.8 s on 3 threads
- seeds 10-12: PASSED in 366 s, FL_JOBS=3, 2026-11-18. T1 full profile: seeds 10-12 x 10000 ops, 0 seeds failed; 300 checks, 48760392 compared queries, 87 reopens, 51490 versions at the end; 366.3 s on 3 threads
- seeds 13-15: PASSED in 352 s, FL_JOBS=3, 2026-11-18. T1 full profile: seeds 13-15 x 10000 ops, 0 seeds failed; 300 checks, 48692066 compared queries, 70 reopens, 51596 versions at the end; 352.4 s on 3 threads
- seeds 16-18: PASSED in 374 s, FL_JOBS=3, 2026-11-18. T1 full profile: seeds 16-18 x 10000 ops, 0 seeds failed; 300 checks, 48803295 compared queries, 80 reopens, 51592 versions at the end; 373.6 s on 3 threads
- seeds 19-21: PASSED in 366 s, FL_JOBS=3, 2026-11-18. T1 full profile: seeds 19-21 x 10000 ops, 0 seeds failed; 300 checks, 48894684 compared queries, 82 reopens, 51776 versions at the end; 366.4 s on 3 threads
- seeds 22-24: PASSED in 370 s, FL_JOBS=3, 2026-11-18. T1 full profile: seeds 22-24 x 10000 ops, 0 seeds failed; 300 checks, 48956991 compared queries, 78 reopens, 51572 versions at the end; 369.6 s on 3 threads
- seeds 25-30: PASSED in 744 s, FL_JOBS=6, 2026-11-18. T1 full profile: seeds 25-30 x 10000 ops, 0 seeds failed; 600 checks, 98137024 compared queries, 151 reopens, 103757 versions at the end; 743.9 s on 6 threads
- seeds 31-36: PASSED in 738 s, FL_JOBS=6, 2026-11-18. T1 full profile: seeds 31-36 x 10000 ops, 0 seeds failed; 600 checks, 97454326 compared queries, 158 reopens, 102962 versions at the end; 738.1 s on 6 threads
- seeds 37-39: PASSED in 358 s, FL_JOBS=3, 2026-11-18. T1 full profile: seeds 37-39 x 10000 ops, 0 seeds failed; 300 checks, 48725377 compared queries, 67 reopens, 51622 versions at the end; 358.0 s on 3 threads
- seeds 40-42: PASSED in 394 s, FL_JOBS=3, 2026-11-18. T1 full profile: seeds 40-42 x 10000 ops, 0 seeds failed; 300 checks, 49078506 compared queries, 70 reopens, 51805 versions at the end; 393.3 s on 3 threads
- seeds 43-45: PASSED in 363 s, FL_JOBS=3, 2026-11-18. T1 full profile: seeds 43-45 x 10000 ops, 0 seeds failed; 300 checks, 48773230 compared queries, 70 reopens, 51477 versions at the end; 363.1 s on 3 threads
- seeds 46-48: PASSED in 374 s, FL_JOBS=3, 2026-11-18. T1 full profile: seeds 46-48 x 10000 ops, 0 seeds failed; 300 checks, 49043361 compared queries, 76 reopens, 51799 versions at the end; 374.2 s on 3 threads
- seeds 49-51: PASSED in 362 s, FL_JOBS=3, 2026-11-18. T1 full profile: seeds 49-51 x 10000 ops, 0 seeds failed; 300 checks, 49077678 compared queries, 84 reopens, 51709 versions at the end; 361.4 s on 3 threads
- seeds 52-54: PASSED in 370 s, FL_JOBS=3, 2026-11-19. T1 full profile: seeds 52-54 x 10000 ops, 0 seeds failed; 300 checks, 49046797 compared queries, 86 reopens, 51766 versions at the end; 369.7 s on 3 threads
- seeds 55-57: PASSED in 358 s, FL_JOBS=3, 2026-11-19. T1 full profile: seeds 55-57 x 10000 ops, 0 seeds failed; 300 checks, 48484444 compared queries, 86 reopens, 51236 versions at the end; 358.1 s on 3 threads
- seeds 58-60: PASSED in 363 s, FL_JOBS=3, 2026-11-19. T1 full profile: seeds 58-60 x 10000 ops, 0 seeds failed; 300 checks, 48863235 compared queries, 68 reopens, 51643 versions at the end; 363.6 s on 3 threads

## Full T4 progress (runs 1-200, one SIGKILL crash child each; one line per batch, appended by scripts/t4_batches.sh)
- T4 runs 1-20: PASSED in 2 s, FL_JOBS=3, 2026-11-19. T4 runs 1-20: 0 failed; 20 killed (3 by timer), in-flight op present in 8; 2.0 s
- T4 runs 21-40: PASSED in 2 s, FL_JOBS=3, 2026-11-19. T4 runs 21-40: 0 failed; 20 killed (4 by timer), in-flight op present in 6; 1.9 s
- T4 runs 41-60: PASSED in 2 s, FL_JOBS=3, 2026-11-19. T4 runs 41-60: 0 failed; 20 killed (6 by timer), in-flight op present in 7; 1.9 s
- T4 runs 61-80: PASSED in 2 s, FL_JOBS=3, 2026-11-19. T4 runs 61-80: 0 failed; 20 killed (3 by timer), in-flight op present in 5; 1.9 s
- T4 runs 81-100: PASSED in 2 s, FL_JOBS=3, 2026-11-19. T4 runs 81-100: 0 failed; 20 killed (10 by timer), in-flight op present in 6; 1.8 s
- T4 runs 101-120: PASSED in 2 s, FL_JOBS=3, 2026-11-19. T4 runs 101-120: 0 failed; 20 killed (5 by timer), in-flight op present in 4; 1.9 s
- T4 runs 121-140: PASSED in 2 s, FL_JOBS=3, 2026-11-19. T4 runs 121-140: 0 failed; 20 killed (6 by timer), in-flight op present in 7; 1.9 s
- T4 runs 141-160: PASSED in 2 s, FL_JOBS=3, 2026-11-19. T4 runs 141-160: 0 failed; 20 killed (8 by timer), in-flight op present in 4; 2.1 s
- T4 runs 161-180: PASSED in 2 s, FL_JOBS=3, 2026-11-19. T4 runs 161-180: 0 failed; 20 killed (8 by timer), in-flight op present in 6; 1.8 s
- T4 runs 181-200: PASSED in 3 s, FL_JOBS=3, 2026-11-19. T4 runs 181-200: 0 failed; 20 killed (5 by timer), in-flight op present in 5; 2.1 s
