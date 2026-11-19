# ForgetLSM

Erasure-aware bitemporal storage for auditable records. C++17 engine on RocksDB, React console, Python tooling.
Team: Sashank T (1RV24CS253), Sathvik K Y (1RV24CS255). RVCE DBMS Lab CD252IA.

## Source of truth

- `docs/spec.md` is the Design spec (decisions D1–D22, data model, operations, algorithms, erasure sequence, cleanup, audit, concurrency, interfaces). `docs/evaluation.md` has tests T1–T21, the ten-step demo, experiments E1–E6, figures F1–F8. `docs/overview.md` has scope C1–C13, deliverables D1–D6, roadmap and gates.
- If this file and the docs disagree, the docs win. If the docs are silent or ambiguous, STOP and ask. Never invent behaviour.
- `docs/design/console.html` is the clickable UI prototype (open in a browser). It shows the target look and the presenter mode. Its data is mock; the real UI must use the engine.

## How we work (read first)

The person prompting does not write code and will pause when their token allowance runs out, so work must be resumable.

1. ONE phase at a time (see Phases). Do not start the next until this phase's gate is green.
2. Tests first: write the failing tests named in the gate, then implement.
3. Never weaken or delete a test to pass it. If a test looks wrong, say so and ask.
4. After each green gate: run the whole suite, commit (`phase N: <what>`), update `STATUS.md`.
5. `STATUS.md` is the memory between sessions. Keep it: current phase, done, next 3 steps, decisions made, open questions, exact commands to run. Read it at the start of every session. Update it before you stop, and whenever a session is getting long.
6. Work in small steps. Commit at every green test run, not only at gates, so a cut-off session loses nothing.
7. No new dependencies without asking. RocksDB and OpenSSL versions are pinned in `third_party/VERSIONS` in P0 and never changed.
8. Never fake results. Numbers shown in the UI or report come from the engine or files it wrote. Fixtures live only in `ui/fixtures/`, labelled "Sample data, not measured".
9. End each phase with: what works, how to run it, what to try by hand (exact commands), what is missing.

## Working rules (standing, from Prompt 7 on; they override older rules where they differ)

1. Do NOT stop to ask about spec ambiguities. Pick the recommended option, record it as an ADR, keep going, and list those choices in the report. Stop only if a gate fails twice for the same reason, or a choice would contradict explicit spec text or change the data layout or interface of something that already passed a gate.
2. Run `make test` after every prompt. Run `make tsan` and the fresh-clone check (`scripts/ci.sh`) ONLY at gate prompts (Gate 2, Gate 3, core freeze) or when concurrency code changed.
3. Keep: tests first, one deliberate-failure check per new test family, small commits, push at the end of each prompt. Do not re-read whole docs, only the sections the prompt needs.
4. No progress commentary or recaps between steps. After each prompt print a SHORT report (under 20 lines): gate result, test count, commit hash, decisions made, anything skipped or failing, CPU temperature. This replaces the long STATUS REPORT format below.
5. Keep the existing thread and heat limits (FL_JOBS, default 3; nice -n 10 for long runs) as they are.

## Fixed decisions (summary; the spec has the full text)

- Valid time int32 days since 1970-01-01 (UTC); open end = INT32_MAX. Transaction time int64 microseconds from an injected clock, strictly increasing; one commit = one transaction time. Intervals half-open [start, end).
- A version matches query (v, k) when valid_start ≤ v < valid_end and tx_start ≤ k < tx_end. Corrections split intervals inside one WriteBatch (spec §4). Invariants I1–I4 are tested.
- RocksDB column families: `versions`, `subject_index` (E ext-id→token, S token→counts, V token/record/version), `policy_state` (R retention, H hold, Q request, X blocked marker), `audit_meta` (M erased marker: token, request_id, erased_at, versions_erased). Keys are token-first with one-letter prefixes. Subject token = 128 random bits.
- Encryption: per-subject AES-256-GCM (OpenSSL EVP), 96-bit nonce, AAD = token‖record_id‖version_id. Key store = one 32-byte file per subject named by token hex, in a directory OUTSIDE RocksDB. Removal = overwrite zeros, fsync, unlink, fsync directory.
- Erasure: states REQUESTED, POSTPONED/AUTHORIZED, ACCESS_BLOCKED, KEY_REMOVED, CLEANUP_PENDING, COMPLETED; seven steps as in spec §6, durable and restart-safe, with failpoints for crash tests. Whole subject only. Retention is active while today < retention_until. Holds: SUBJECT and RECORD. Postponement reasons RETENTION_ACTIVE and/or HOLD_ACTIVE, with recheck_day.
- Read results: after ACCESS_BLOCKED every read returns ERASED. After the tombstone step the external ID no longer resolves, so reads by external ID return NOT_FOUND and only `token-status` still answers ERASED. Writes from authorization onward return SUBJECT_ERASING. A later insert of the same external ID creates a new subject.
- Cleanup scheduler (configs C, D): earliest-deadline-first, budget B = maximum concurrent jobs (default 1), each job flushes all column families then CompactRange with bottommost_level_compaction = kForce; optional coalescing (span ≤ 128 MiB, within 5 s); default cleanup deadline 5 s; DEADLINE_MISSED is logged. Background cleanup (configs A, B) polls the file check once per second.
- File check (SST scan via SstFileReader + WAL scan for the subject's canary/token) must reach 0 hits before COMPLETED.
- Audit log: append-only JSON lines in a directory outside RocksDB; SHA-256 chain over canonical bytes, genesis 32 zero bytes; checkpoint file in a separate directory. `verify-log` returns OK or one of HASH_MISMATCH, CHAIN_BREAK, SEQ_GAP, CHECKPOINT_MISMATCH, MALFORMED, with the sequence number.
- Time is injected (`--clock real|sim`); the demo and all tests use the simulated clock.
- Platform: native Ubuntu (22.04 or newer), Claude Code in the terminal. Repo lives on the Linux filesystem.

## Status report format (end EVERY phase prompt reply with this)

Print a block headed `STATUS REPORT` containing: prompt id; git commit hash and `git status --short` (must be clean); output of `make test` (last 15 lines plus pass/fail counts); the exact gate command run and its result; list of new/changed files (paths only); decisions you made that are not in the docs; anything skipped, stubbed or failing; the exact commands I can run by hand to see it work. Do not claim success without pasting the real command output.

## Interfaces

One binary: `forgetlsm --db DIR --keys DIR --log DIR [--clock real|sim] [--encrypt on|off] [--cleanup background|prioritized] [--json] COMMAND`
Commands: `insert`, `correct`, `read --mode current|valid|known|bitemporal|history`, `retention set`, `hold place`, `hold release`, `erase request [--stop-after block]|resume|status|cancel`, `token-status`, `verify-log`, `inspect-files`, `clock advance`, `serve` (one JSON object per line in, one JSON line out; document in `docs/protocol.md`).
Benchmark driver: `fl_bench --trace FILE --config A|B|C|D --out DIR`, linking the same library in-process. Configs: A encryption off + background cleanup, B on + background, C off + prioritized, D on + prioritized.

## Repo layout

```
CMakeLists.txt  third_party/VERSIONS  STATUS.md  Makefile
src/engine/   store, keys, policy, erasure, cleanup, filecheck, audit, clock
src/cli/      forgetlsm        src/bench/   fl_bench
tests/        GoogleTest unit + tests/e2e (script-driven), tests/e2e/demo.expected
scripts/      ci.sh demo.sh gen_traces.py run_all.sh make_figures.py
bridge/       FastAPI bridge: spawns `forgetlsm serve`, HTTP + WebSocket
ui/           React 18 + TypeScript + Vite (see UI)
analysis/     CSV -> figures F1–F8, PostgreSQL catalogue loader (six tables)
docs/         spec.md evaluation.md overview.md protocol.md design/ report/
```

## Phases and gates (mapped to the roadmap weeks and gates)

- **P0 Skeleton (wk 1).** CMake, `scripts/ci.sh`, pinned RocksDB/OpenSSL, key encoding for the four column families, trace schema, Makefile with `make test`, `make demo`. Gate: `ci.sh` passes from a clean clone.
- **P1 Reference model + store (wk 2–3).** In-memory reference model with all query modes and the correction algorithm; RocksDB wrapper; insert_record/correct in one WriteBatch; random operation generator; differential test. Gate: T2 passes on the engine (and the spec §4 worked example: CGPA 9.2, correction to 9.5 effective 2027-03-01 → three versions; (v 2027-03-05, k 2027-03-06) → 9.2; k 2027-03-11 → 9.5).
- **P2 Concurrency + registry (wk 4).** Subject locks, commit mutex, failpoints, crash test, subject registry, trace replayer. **Gate 1: T1, T2, T3, T4, T15 pass.**
- **P3 Policy + erasure front half (wk 5).** Erasure check in every read/write path, eligibility engine, holds, postponement and recheck, request persistence, steps 1–3. Gate: T5, T6, T16.
- **P4 Keys + tombstone (wk 6).** Key Manager (key store, AES-GCM, cache, removal), tombstone batch and marker, recovery of steps 1–5, config flags A–D. **Gate 2: T5–T10, T16, T18 (T8 up to step 5).**
- **P5 Cleanup + audit (wk 7).** Deadline queue, budget B, flush+CompactRange, coalescing flag; audit log with chain, checkpoint, verify; events wired into steps 1–7. Gate: T14, T19, T20.
- **P6 File check + bench driver (wk 8).** SST/WAL check with preconditions, background polling for A and B, statistics export, `fl_bench`, trace generator, environment manifest. **Gate 3: T8 complete, T11, T12, T13, T17; `fl_bench` replays a small trace in A–D.**
- **P7 CLI, serve, demo (wk 9).** All commands, `serve` protocol, `scripts/demo.sh` for the ten demo steps, PostgreSQL schema and CSV loader, pilot runs, run-all script. **Core freeze: T1–T21 pass, `make demo` passes against `tests/e2e/demo.expected`.** This is the acceptance test of the engine. Do not start P8 before it passes.
- **P8 UI console (starts after P7).** See UI. Gate: the three screens and presenter mode work against a live `serve` process.
- **P9 Experiments + analysis (wk 10–11).** E1–E6, F1–F8 from one command, three valid runs per cell. **Gate 4.**
- **P10 Report + release (wk 12).** Tag v1.0, clean-checkout test (fresh clone, build, tests, demo).

If time is short, cut in this order: stretch items, UI Results screen and polish, E4 reduced, E6, coalescing part of E3. Never cut T1–T21, E1, E2, the file check, the audit log, or presenter mode.

## Demo contract (`make demo` / `scripts/demo.sh`)

- Runs the ten steps in `docs/evaluation.md` §2 on fresh directories, config D, simulated clock, one synthetic subject S000001, under five minutes, printing each result.
- Fixed dataset: CGPA record 9.2 valid from 2027-01-01 with retention_until 2027-06-30; advisory-note record with retention_until 2027-03-31; correction to 9.5 effective 2027-03-01; clock stops 2027-01-01, 2027-03-10, 2027-03-15, 2027-06-01, 2027-07-01.
- Output is deterministic (timestamps from the simulated clock; no wall-clock values). `tests/e2e/demo.expected` is generated from the engine once its behaviour is reviewed by both team members, then locked.
- DECIDED (docs/decisions.md, ADR-1): demo step 7 needs the erasure paused after ACCESS_BLOCKED. `erase request --stop-after block` stores `stop_after=block` in the Q entry (durable, honoured after restart); the sequence halts there and `erase resume REQUEST_ID` continues with steps 4-7. Before the tombstone reads return ERASED and writes SUBJECT_ERASING; after it, reads by external ID return NOT_FOUND and `token-status` returns ERASED. Default is no stop. Demo steps 6-8 use the option; benchmarks never do.
- Backup recording: after P7 passes, record a terminal screencast of `make demo` (asciinema or similar, saved under `docs/demo/`). It is the fallback if the live demo fails.

## UI (P8)

Stack: React 18, TypeScript, Vite; plot written as SVG in React with d3-scale and d3-array for maths; Framer Motion for the erasure animation; plain CSS tokens; Vitest for logic, Playwright for one end-to-end run. A FastAPI bridge starts `forgetlsm serve` and relays JSON lines. The UI never reads RocksDB or key files directly. The CLI stays the real interface; the UI is a presentation console.

Screens (see `docs/design/console.html`): Record timeline (valid time x, transaction time y, version rectangles, v/k pickers), Erasure panel (request form, seven steps with timestamps, postponement reasons, file-check hits, key icon, verify-log chain strip), Results (plots from the benchmark CSVs; mock data labelled until real). Read-mostly: inserts, corrections, holds and clock advances come from the presenter or CLI.

Presenter mode: ten demo steps, one click each, showing the matching CLI command and its real output; Next, Restart, Exit; ArrowRight and Escape keys. In the real build each step calls `POST /api/demo/:n`, which runs the real engine command.

Bridge API: `GET /api/state`, `GET /api/query`, `POST /api/erasure`, `DELETE /api/erasure/:id`, `POST /api/verify`, `POST /api/demo/:n`, `WS /api/events`, `GET /api/results/:experiment`.

Look ("strata"): dark ink ground (#0a131b), teal = valid, amber = hold/postponed, red = erased/tampered, IBM Plex Sans and Plex Mono. A faint layered backdrop of transaction-time slices with record rectangles; on key removal the subject's rectangles dissolve into scrambled hex and fade and the key icon fades; the audit chain lights up link by link on verify and a tampered link breaks red. Respect `prefers-reduced-motion`; keep keyboard focus visible; must work at a projector size (1280×720) with large type.

## Definition of done

`make demo` passes and matches `demo.expected`; T1–T21 pass in every applicable config from `scripts/ci.sh`; E1–E6 have three valid runs each and `scripts/make_figures.py` regenerates F1–F8; the console runs the presenter mode against the live engine; the backup recording exists; README has Ubuntu build steps; limits from the Overview stay in the report.
