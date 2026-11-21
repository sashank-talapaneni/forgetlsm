# Prompt plan (22 prompts). One prompt at a time; paste the STATUS REPORT back before getting the next.
| # | Phase | What it builds | Gate |
|1|P0|Toolchain, pins, layout, CI, key encoding, trace schema|ci.sh from clean clone|
|2|P1a|In-memory reference model, all read modes, correction algorithm, invariants I1-I4|T2 on model, spec §4 example|
|3|P1b|RocksDB wrapper, 4 CFs, Clock, insert/correct/reads/history in WriteBatch, op generator, differential test|T2 on engine|
|4|P2a|Subject locks, commit mutex, subject registry, failpoints|T3, T4|
|5|P2b|Crash test, trace replayer|Gate 1: T1-T4, T15|
|6|P3a|Retention, holds, eligibility engine, erasure check in all paths|T5, T6|
|7|P3b|Request persistence, steps 1-3, postponement/recheck, --stop-after/resume, T21|T16, T21|
|8|P4a|Key Manager, AES-GCM, key store, removal|T7-T10 parts|
|9|P4b|Tombstone, marker, recovery steps 1-5, config flags A-D|Gate 2|
|10|P5a|Cleanup scheduler|T14, T20|
|11|P5b|Audit log, chain, checkpoint, verify, wire events|T19|
|12|P6a|File check SST/WAL, background polling|T11-T13|
|13|P6b|Stats export, fl_bench, trace generator, manifest, T17, snapshot floor (ADR-17, ADR-18)|Gate 3 (passed 2026-11-19)|
|14|P7a|Full CLI + serve protocol (docs/protocol.md), describe_subject, cleanup_start_paused (ADR-19)|CLI e2e (passed 2026-11-19)|
|15|P7b|demo.sh, demo.expected, PostgreSQL schema/loader, pilot runs (DONE: ADR-21-23; core frozen at 9197817)|Core freeze Do not lock demo.expected until demo step 4 lists every blocker, matching the engine output (on 2027-03-15 that includes the advisory note, retention_until 2027-03-31; ADR-17 item 2).|
|16|P8a|FastAPI bridge + API tests (DONE: ADR-24, 17 API tests)|API tests|
|17|P8b|React/Vite foundation (light projector theme, ADR-25), app shell, Timeline screen (DONE: 25 Vitest tests, build, screenshots in docs/screens/)|Vitest + live check|
|17b|P8b|Design pass (DONE: ADR-26): design system, dark strata default + light toggle, terminal drawer, Overview, tabs/compact wall, parallel as-of reads, motion, focus audit, 3 screenshot review rounds|Vitest 51 + build + make test|
|18|P8c|Erasure panel, hash-chain strip, presenter mode; Records screen: validated forms for insert, correct, hold (place/release) and retention, with client-side validation plus the bridge's 400 messages shown next to each field, and the CLI command with its exact output after each action; thin bridge endpoints wrapping the matching forgetlsm session commands, each with a test and documented in docs/protocol.md (added at Prompt 17)|Playwright run of 10 steps; API tests per new endpoint — done 2026-11-20 (ADR-27)|
|19|P8d|Results screen, polish, projector size, reduced motion (DONE: ADR-28; Results from measured pilot runs only, demo run twice through the UI 10/10 identical, review rounds in docs/screens/p19/)|Playwright|
|19b|P10 (early)|Part 4 DONE: docs/sql/practice.md (20 verified exercises, scripts/sql_run.py). Part 3 DONE (ADR-29): 25 catalogue constraints + test, docs/sql/queries.sql + outputs.txt, docs/nosql/operations.md. Part 2 DONE: README.md, clean-checkout check (pass), docs/DEMO_CHECKLIST.md|make test, clean clone|
|19c|P10 (early)|Step 1 DONE: pilots rerun on 62263d6 (A, B, C, D at 1,000; D at 10,000), catalogue + SQL docs + screenshots refreshed. Step 2 DONE: home path masked by the generators. Step 3 DONE: docs/recording/demo.webm (ui/scripts/record.sh). Step 4 DONE: make test 266/266. Prompt 19c DONE|
|20-21|P9|DONE 2026-11-21 15:34 (86 of 86 planned runs clean; figures, tables and final checks done), final plan ADR-33: tier 1 (all 38 earlier runs superseded, redone under turbo off, ADR-32); then on the user's go: 2a outputs, 2b final checks (no second tsan), 2c one A and one B run at E2 5%, then finished; 2d E4 100,000 subjects deferred (future work, not part of this submission; `--tier 2c` kept); other A/B erasure cells cut. Before: run_all (ADR-31), 138 runs, frozen commit 08b406a; E1 done; overlap test rejected overlap; active cells first, A/B idle waits last; est. finish 2026-11-21 13:00-14:00. Results screen E1-E6 view, make_figures.py and experiment_views.sql written (figures and SQL tables generated after the last run)|
|20|P9a|run_all.sh, E1-E3|cells with 3 runs|
|21|P9b|E4-E6, make_figures F1-F8, SQL tables|Gate 4|
|22|P10|README, clean-checkout test, demo recording, tag v1.0|D1-D6|
