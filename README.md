# ForgetLSM

Erasure-aware bitemporal storage for auditable records: a C++17 engine on RocksDB, with a React console and Python tooling.
RVCE DBMS Lab CD252IA, by Sashank T (1RV24CS253) and Sathvik K Y (1RV24CS255).

Design: `docs/spec.md`. Tests and demo: `docs/evaluation.md`. Scope and roadmap: `docs/overview.md`. Decisions: `docs/decisions.md`. Progress: `STATUS.md`.

## Build on Ubuntu (22.04 or newer)

```bash
sudo apt-get update
sudo apt-get install -y build-essential cmake ninja-build git libssl-dev python3
git clone <repo-url> forgetlsm && cd forgetlsm
scripts/ci.sh          # fetches and builds the pinned RocksDB, builds everything, runs all tests
```

The first run builds RocksDB from source into `third_party/rocksdb/` (a few minutes). Later runs reuse it.
Pinned versions are in `third_party/VERSIONS` and never change: RocksDB v10.6.2 built from source, OpenSSL 3.0.13 from the system, GoogleTest v1.17.0 fetched by CMake.
CMake needs network access the first time it fetches GoogleTest.

### Parallel jobs (`FL_JOBS`)

Builds and tests use 3 parallel jobs by default, because building on all cores overheats the development
laptop. `FL_JOBS` overrides this everywhere: the RocksDB build in `scripts/fetch_rocksdb.sh`, the make/ninja
build and the `ctest -j` run in `scripts/ci.sh` and the Makefile, and the worker threads inside the tests
(T1, T3 on the store, the concurrency tests, which use at least 2).

```bash
FL_JOBS=2 make test     # gentler
FL_JOBS=12 scripts/ci.sh  # faster on a well-cooled machine
```

`make test`, `make t1-full`, `make t4-full` and `make tsan` run under `nice -n 10`.

## Everyday commands

| Command | What it does |
|---|---|
| `make test` | Build (incremental) and run every test except the long T1 and T4 profiles (it runs T4's 20-run short profile) |
| `make t1-full` | Full T1 differential profile (seeds 1-60 x 10,000 ops; reduced from 1-100, see ADR-7), under `nice -n 10`; `T1_SEEDS=1-10 make t1-full` runs one batch |
| `make t4-full` | Full T4 crash test (200 SIGKILL runs, one child process at a time), under `nice -n 10`; `T4_RUNS=1-20 make t4-full` runs a part; `scripts/t4_batches.sh` runs it in resumable batches |
| `build/tests/forgetlsm_replay_driver TRACE NEW_DB_DIR [--deterministic] [--csv FILE] [--outputs]` | Replay a JSON-lines trace (docs/trace-schema.md) against a fresh store; e.g. `tests/data/worked_example.jsonl` |
| `make tsan` | ThreadSanitizer build in `build-tsan/` and run of the store, lock, concurrency and failpoint tests |
| `make ci` | Same as `scripts/ci.sh` |
| `make demo` | The ten-step demo (phase P7; not implemented yet) |
| `make clean` | Remove `build/` and `build-tsan/` |
| `make distclean` | Also remove the RocksDB checkout and build |

The binaries are `build/src/cli/forgetlsm` (CLI) and `build/src/bench/fl_bench` (benchmark driver).
Right now only `forgetlsm --version` and `--help` work.

## Layout

```
src/engine/  engine library      src/cli/  forgetlsm      src/bench/  fl_bench
tests/       GoogleTest + e2e    scripts/  ci.sh, fetch_rocksdb.sh
docs/        spec, evaluation, overview, decisions, trace-schema, design/
bridge/ ui/ analysis/            later phases (P7 to P9)
```
