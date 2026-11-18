# STATUS
Phase: P1a (reference model) DONE, 2026-11-18. Next: Prompt 3 (P1b): RocksDB wrapper, 4 CFs, insert/correct/reads in a WriteBatch, differential test T2 on the engine.

## Done
- P0: pins (third_party/VERSIONS), CMake, keys encoding, Status/Result, Makefile, ci.sh, README, trace schema. Gate: fresh-clone ci.sh green.
- P1a:
  - src/engine/clock.{h,cpp}: Clock, SimClock (midnight UTC; days limited to +-106,751,991 so microseconds fit in int64), RealClock, TxTimeSource (D3: strictly increasing, previous + 1 on ties or a clock going backwards), day helpers (DayFromCivil, FormatDay, ParseDay).
  - src/engine/model.{h,cpp}: ReferenceModel with insert_record, correct (spec §4 step by step, applied to a copy of the record and swapped in), read_current/valid_at/known_at/bitemporal/history, closed-version log for I2.
  - src/engine/invariants.{h,cpp}: check_invariants, I1-I4, with descriptive errors.
  - src/engine/opgen.{h,cpp}: seeded generator (insert, correct shapes random/nested/adjacent/identical/open_end/spanning, deliberate errors, clock advances). tests/model_driver.h applies the ops to the model (Prompt 3 adds the store).
  - Tests: clock_test, model_test (T2, boundaries, shapes, errors, limit, T3 with 50 seeds x 2000 ops, determinism), invariants_test, opgen_test. 92 tests total. A mutation check showed T3 catches a model that does not close versions (I2) and one that does not count them (I4).

## Next 3 steps (Prompt 3, P1b)
1. Write failing tests: T2 on the engine and a differential test (model vs store) driven by OpGenerator + a StoreDriver.
2. RocksDB wrapper with the four column families (D20 options), Clock injection, insert/correct in one WriteBatch, all read modes, history.
3. Differential runs (T1 shape: random ops, boundary queries every 100 ops).

## Decisions made (not in spec)
- ADR-2 key bytes, ADR-3 trace args, ADR-4 OpenSSL pin meaning, ADR-5 model details (ordinals in §4 write order; empty reads; version limit tested with a lower test-only limit; insert at INT32_MAX rejected; failed ops draw no tx time).
- SimClock days are limited to [-106,751,991, 106,751,991] (midnight must fit in int64 microseconds); set_day and advance_days fail outside it.
- RocksDB pin moved from v10.10.1 to v10.6.2 during P0 (C++17). Commit 2583d4e's message still says v10.10.1; VERSIONS is what counts.
- Binaries are in build/src/cli/forgetlsm and build/src/bench/fl_bench.
- No git remote is configured, so `git push` fails until the team adds one.

## Open questions
- None about the spec. Needs a git remote URL for `git push`.

## Commands
- `make test`: build and run all tests (T3 takes about 11 s)
- `build/tests/forgetlsm_tests --gtest_filter='ModelTest.T2*'`: prints the T2 version table
- `build/tests/forgetlsm_tests --gtest_filter='ModelRandom.*'`: T3 and determinism
- `scripts/ci.sh`: full CI (fetches RocksDB on first run)
- Fresh-clone gate: `git clone . /tmp/fl && cd /tmp/fl && scripts/ci.sh`
