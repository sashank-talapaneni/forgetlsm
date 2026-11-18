# STATUS
Phase: P1b (RocksDB store), Prompt 3. All code is committed and green. ONE STEP LEFT: the full T1 profile has not finished yet. Do not start Prompt 4 until it passes.

## Where Prompt 3 stopped (2026-11-18 21:32, session wound down on request)
- Full T1 profile: seeds 1-42 PASSED (0 failures), seeds 43-100 NOT RUN YET. The runner was stopped cleanly between batches; nothing is half-done. See "Full T1 progress" at the end.
- Remaining: 58 seeds = 20 batches of about 6 min = about 2 h on 3 threads. Resume with step 1 below; the script starts at seed 43 by itself.
- The earlier `make t1-full` run used all 22 hardware threads (the T1 pool ignored FL_JOBS), which is the likely cause of the overheating shutdown. Fixed in d5ce37b: T1 threads = FL_JOBS (default min(6, hw)); `T1_SEEDS=first-last` runs one part of the full profile; one progress line per seed. make test 133/133 with FL_JOBS=3 (fast profile 65 s on 3 threads).
- The full T1 profile runs in batches through `scripts/t1_batches.sh` under nice -n 10. Seeds 1-24 ran as 3-seed batches on 3 threads (about 6 min each, CPU package about 66 C). Seeds 25-36 ran as 6-seed batches on 6 threads: no speedup (about 740 s per batch), because Claude Code's commands run under a 3-CPU cgroup quota (cpu.max 300000/100000) that the user set on purpose; do not change it. From seed 37 (2026-11-18 21:18): back to 3-seed batches on 3 threads (the script default). Before each batch the script pauses while the charger is unplugged (AC0 online = 0) or while the CPU package is above 90 C (resumes below 75 C). After each batch the script appends a line to "Full T1 progress" at the end of this file, commits and pushes. It resumes after the last PASSED line and stops at the first failure.

## Left of Prompt 3
1. Run or resume the batches: `FL_JOBS=3 BATCH=3 nohup scripts/t1_batches.sh > /tmp/t1-batches.log 2>&1 &` (per-batch logs in /tmp/forgetlsm-t1/). Watch with `tail -f /tmp/t1-batches.log`.
2. When "Full T1 progress" covers seeds 1-100 with only PASSED lines: set Phase to "P1b DONE", commit `phase 1b: full T1 profile passed`, `git push`.
3. Rerun the fresh-clone gate (the test file changed in d5ce37b): `git clone . /tmp/fl && cd /tmp/fl && FL_JOBS=3 scripts/ci.sh`. Then print the Prompt 3 STATUS REPORT (CLAUDE.md format).

## Done
- P0: pins, CMake, keys, Status/Result, Makefile, ci.sh, README, trace schema.
- P1a: Clock/SimClock/RealClock/TxTimeSource, ReferenceModel, invariants I1-I4, opgen, T2/T3 on the model.
- P1b:
  - src/engine/db.{h,cpp}: Db wrapper, four CFs (+ unused default), pinned_options() (one function, a comment per option), DescribePinnedOptions(), Statistics() ticker map, reopen.
  - src/engine/value_codec.{h,cpp}: versions/S/R values (ADR-6). src/engine/payload_codec.h: PayloadCodec + PlaintextCodec (Prompt 8 adds AES-GCM).
  - src/engine/store.{h,cpp}: Store::insert_record, correct (spec §4 in one WriteBatch), read_current/valid_at/known_at/bitemporal/history under a snapshot, DumpAll. One global write mutex (TODO Prompt 4). check_subject_state() returns OK; it is called in every read and write (P3 fills it in).
  - src/engine/bitemporal.h: Version type shared by the model and the store.
  - StoreInvariantChecker (invariants.h): I1-I4 on what the store holds, read back.
  - Tests: db_test, value_codec_test, store_test (T2 read back from RocksDB, 10 shapes and the error cases vs the model, reopen, counts, every key/value decodes, checker tamper test), differential_test (T1).
  - T1 fast profile in `make test`: seeds 1-10 x 2,000 ops, ~13 s. Full profile `make t1-full`: seeds 1-100 x 10,000 ops (result in the Prompt 3 report).
  - Deliberate-failure check: a store that skips the tx_end rewrite, and one with a wrong left-remainder end, both failed all 10 fast seeds at op 4. Restored afterwards.

## After Prompt 3: next 3 steps (Prompt 4, P2a)
1. Failing tests T3/T4 for concurrency (spec concurrency section).
2. Replace Store::write_mu_ with per-subject locks + a commit mutex; subject registry.
3. Failpoints framework for the later crash tests.

## Decisions made (not in spec)
- ADR-2 key bytes, ADR-3 trace args, ADR-4 OpenSSL pin, ADR-5 model details, ADR-6 value bytes / shared 64 MiB block cache / level_compaction_dynamic_level_bytes=false / T1 query set.
- Store error messages are the same strings as the model's, so the differential test compares full Status values (code and message).
- The default column family exists (RocksDB requires it) and stays empty.
- Inserts and corrections use WriteOptions.sync=false (protocol: ordinary writes); durable_write (sync=true) is ready for erasure state writes.
- The TxTimeSource is owned by the caller and kept across a store reopen. After a real process restart the transaction-time floor must be restored (TODO P2b crash test / recovery).
- A git remote exists (origin, GitHub); `git push` works.
- Build/test parallelism is capped: FL_JOBS (default min(6, nproc)) is passed to the RocksDB build, make/ninja and `ctest -j`; `make t1-full` runs under `nice -n 10`. Reason: the laptop shuts down from heat at 22 threads. The T1 test itself also obeys FL_JOBS (before d5ce37b it used all 22 threads). Never use bare `--parallel`/`$(nproc)`. The session's 3-CPU quota is deliberate (user's choice): use FL_JOBS=3 for long runs.
- RocksDB's CMake uses ccache automatically when it is installed; that is why a fresh-clone RocksDB build can take seconds.

## Open questions
- None.

## Commands
- `make test`: everything except the full T1 profile (~15 s with 6 jobs). `FL_JOBS=N` changes the job count everywhere.
- `make t1-full`: full T1 differential profile in one go; `T1_SEEDS=1-3 make t1-full` runs one batch
- `FL_JOBS=3 BATCH=3 nohup scripts/t1_batches.sh > /tmp/t1-batches.log 2>&1 &`: full T1 in resumable 3-seed batches, commit+push after each; pauses when unplugged or CPU > 90 C (HOT_C/COOL_C override). old logs: /tmp/t1-batches-3threads.log (seeds 4-24), /tmp/t1-batches-6threads.log (25-36)
- `build/tests/forgetlsm_tests --gtest_filter='StoreTest.T2*'`: T2 table read back from RocksDB
- `build/tests/forgetlsm_tests --gtest_filter='Db.DescribesPinnedOptions'`: prints the pinned RocksDB options
- `build/tests/forgetlsm_tests --gtest_filter='Differential.*'`: fast T1 profile
- `scripts/ci.sh`; fresh-clone gate: `git clone . /tmp/fl && cd /tmp/fl && scripts/ci.sh`

## Full T1 progress (seeds 1-100 x 10,000 ops; one line per batch, appended by scripts/t1_batches.sh)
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
