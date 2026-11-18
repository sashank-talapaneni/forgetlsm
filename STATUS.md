# STATUS
Phase: P0 Skeleton DONE (gate green 2026-11-18). Next: Prompt 2, P1a, the in-memory reference model.

## Done (P0)
- Pins in third_party/VERSIONS: RocksDB v10.6.2 (commit fae8a27f), built from source by scripts/fetch_rocksdb.sh; OpenSSL 3.0.13 (system libssl-dev); GoogleTest v1.17.0 (FetchContent, SHA-256 checked).
- CMake (C++17, -Wall -Wextra -Werror), engine library, `forgetlsm` (only --version/--help so far), `fl_bench` stub.
- src/engine/keys.{h,cpp}: key encoding for versions, subject_index (E/S/V), policy_state (R/H/Q/X), audit_meta (M), plus prefix ranges. src/engine/status.{h,cpp}: Status/Result. 35 tests (GoogleTest + cli_smoke).
- docs/trace-schema.md (trace format), docs/decisions.md ADR-2 (key bytes) and ADR-3 (trace args).
- Makefile (make test, make ci, make demo as placeholder, clean, distclean), scripts/ci.sh, README.
- Gate: fresh clone + scripts/ci.sh -> PASS, 35/35 (2m31s including the RocksDB build).

## Next 3 steps (P1a)
1. Write failing tests for the reference model: spec §4 worked example and invariants I1-I4.
2. Build the in-memory reference model with all read modes and the correction algorithm.
3. Random operation generator plus T2 run against the model.

## Decisions made (not in spec)
- ADR-2 key bytes, ADR-3 trace args (docs/decisions.md).
- RocksDB pin moved from v10.10.1 to v10.6.2 during P0, before any engine code used it. 10.7.0 and later need C++20 and spec D1 fixes C++17. Commit 2583d4e's message still says v10.10.1; VERSIONS is what counts.
- Binaries are in build/src/cli/forgetlsm and build/src/bench/fl_bench.

## Open questions
- OpenSSL package: VERSIONS records libssl-dev=3.0.13-0ubuntu3.15, but the machine now has 3.0.13-0ubuntu3.16 (an Ubuntu security update). The library version (3.0.13) matches and CMake checks only that. Should the recorded package revision stay as it is (rule 7) or be noted as 3.16?

## Commands
- `make test`: build and run all tests
- `scripts/ci.sh`: full CI (fetches RocksDB on first run)
- Fresh-clone gate: `git clone . /tmp/fl && cd /tmp/fl && scripts/ci.sh`
- `build/src/cli/forgetlsm --version`
