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

## Everyday commands

| Command | What it does |
|---|---|
| `make test` | Build (incremental) and run every test |
| `make ci` | Same as `scripts/ci.sh` |
| `make demo` | The ten-step demo (phase P7; not implemented yet) |
| `make clean` | Remove `build/` |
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
