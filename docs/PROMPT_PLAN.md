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
|15|P7b|demo.sh, demo.expected, PostgreSQL schema/loader, pilot runs (IN PROGRESS 2026-11-19: session mode + demo.sh done; blocked on the PostgreSQL install and the step 9 decision, ADR-20)|Core freeze Do not lock demo.expected until demo step 4 lists every blocker, matching the engine output (on 2027-03-15 that includes the advisory note, retention_until 2027-03-31; ADR-17 item 2).|
|16|P8a|FastAPI bridge + API tests|API tests|
|17|P8b|React/Vite foundation, strata backdrop, Timeline screen|Vitest + live check|
|18|P8c|Erasure panel, hash-chain strip, presenter mode|Playwright run of 10 steps|
|19|P8d|Results screen, polish, projector size, reduced motion|Playwright|
|20|P9a|run_all.sh, E1-E3|cells with 3 runs|
|21|P9b|E4-E6, make_figures F1-F8, SQL tables|Gate 4|
|22|P10|README, clean-checkout test, demo recording, tag v1.0|D1-D6|
