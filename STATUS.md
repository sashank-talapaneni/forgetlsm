# STATUS
Phase: P1b (RocksDB store), Prompt 3. All code is committed and green. ONE STEP LEFT: the full T1 profile has not finished yet. Do not start Prompt 4 until it passes.

## Where Prompt 3 stopped (2026-11-18, session wound down on request)
- After the shutdown: `git fsck --full` was clean (one harmless dangling empty tree). build/, the RocksDB build/install and all /tmp/forgetlsm-* test databases were deleted, and everything was rebuilt from source (RocksDB source checked at fae8a27).
- `make test`: 133/133 passed (26.6 s).
- Fresh-clone gate `git clone . /tmp/fl && cd /tmp/fl && scripts/ci.sh`: PASS, 133/133, at commit 2cad1ad (code is the same as HEAD; later commits change only STATUS.md).
- `make t1-full` (seeds 1-100 x 10,000 ops) was started under nohup and STOPPED before it finished, when the session was wound down. No result yet; it prints only at the end. /tmp/t1.log holds the partial log.

## Left of Prompt 3
1. Run the full T1 profile until it finishes: `nohup make t1-full > /tmp/t1.log 2>&1 &`, then check `tail -20 /tmp/t1.log` (look for `[  PASSED  ] 1 test` and `100% tests passed`). Runtime unknown; the ctest timeout is 4 h.
2. If it passes: write the result (time, seeds, ops) into this file, set Phase to "P1b DONE", commit `phase 1b: full T1 profile passed`, `git push`.
3. Print the Prompt 3 STATUS REPORT (CLAUDE.md format), with the fresh-clone ci.sh result above (rerun it if the code changed).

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
- Build/test parallelism is capped: FL_JOBS (default min(6, nproc)) is passed to the RocksDB build, make/ninja and `ctest -j`; `make t1-full` runs under `nice -n 10`. Reason: the laptop shuts down from heat at 22 threads. Never use bare `--parallel`/`$(nproc)`.
- RocksDB's CMake uses ccache automatically when it is installed; that is why a fresh-clone RocksDB build can take seconds.

## Open questions
- None.

## Commands
- `make test`: everything except the full T1 profile (~15 s with 6 jobs). `FL_JOBS=N` changes the job count everywhere.
- `make t1-full`: full T1 differential profile (run as `nohup make t1-full > /tmp/t1.log 2>&1 &`)
- `build/tests/forgetlsm_tests --gtest_filter='StoreTest.T2*'`: T2 table read back from RocksDB
- `build/tests/forgetlsm_tests --gtest_filter='Db.DescribesPinnedOptions'`: prints the pinned RocksDB options
- `build/tests/forgetlsm_tests --gtest_filter='Differential.*'`: fast T1 profile
- `scripts/ci.sh`; fresh-clone gate: `git clone . /tmp/fl && cd /tmp/fl && scripts/ci.sh`
