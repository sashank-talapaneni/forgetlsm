# ForgetLSM

Erasure-aware bitemporal storage for auditable records: a C++17 engine on RocksDB, a FastAPI bridge, a React console and Python tooling.
RVCE DBMS Lab CD252IA, by Sashank T (1RV24CS253) and Sathvik K Y (1RV24CS255).

ForgetLSM keeps the full history of every record in two time dimensions: valid time (when a fact was true) and transaction time (when the database learned it). A correction never overwrites anything. You can ask what was true on a day, as the database knew it on another day. It can also erase a data subject on request, and prove the erasure:

1. **Eligibility.** The request waits while a retention period or a legal hold is active, and names every blocker.
2. **Access blocked.** Every read returns ERASED and every write is refused.
3. **Key destroyed.** The subject's AES-256-GCM key file is overwritten, fsynced and unlinked, so the ciphertext still on disk is unreadable.
4. **Tombstones.** Range deletions remove the subject's keys, and the external ID stops resolving.
5. **Cleanup and file check.** A deadline-ordered compaction removes the bytes from the SST files, and a file check of every SST and WAL file must find 0 hits before the request is COMPLETED.

Every step goes into an append-only, SHA-256 hash-chained audit log that `verify-log` checks.

Where to read more: design `docs/spec.md`; tests, demo and experiments `docs/evaluation.md`; scope `docs/overview.md`; decisions `docs/decisions.md` (ADR-1 to ADR-33); progress `STATUS.md`.

## Status (2026-11-20)

| Part | State |
|---|---|
| Engine, CLI, `serve`/`session`, `fl_bench` | done; core frozen at commit 9197817 (T1-T21 and the ten-step demo pass) |
| Bridge and console (Overview, Timeline, Records, Erasure, Audit chain, Results, Demo presenter) | done |
| PostgreSQL results catalogue | done (six tables, constraints, loader) |
| Experiments E1-E6 and figures F1-F8 | done (86 clean runs, ADR-33 plan; figures `docs/report/figures/`, tables `docs/report/tables/`; run files in `results/`, not in git). A/B erasure-burst repeats cut and E4 at 100,000 subjects deferred (future work), ADR-33 |
| Demo backup recording | `docs/recording/demo.webm` (`ui/scripts/record.sh`) |
| Report, tag v1.0 | not done |

## 1. Build on Ubuntu (22.04 or newer)

```bash
sudo apt-get update
sudo apt-get install -y build-essential cmake ninja-build git libssl-dev python3 python3-venv
git clone https://github.com/sashank-talapaneni/forgetlsm.git && cd forgetlsm
make build        # fetches and builds the pinned RocksDB (first time only, several minutes), then the engine
```

Pinned versions are in `third_party/VERSIONS` and never change: RocksDB v10.6.2 (built from source into `third_party/rocksdb/`), OpenSSL 3.0.13 (system `libssl-dev`), GoogleTest v1.17.0 (fetched by CMake, so the first build needs network access).

Binaries: `build/src/cli/forgetlsm` (the CLI) and `build/src/bench/fl_bench` (the benchmark driver).

**Parallel jobs.** Builds and tests use 3 jobs by default (`FL_JOBS`), because building on all cores overheats the development laptop. To change it: `FL_JOBS=2 make test` or `FL_JOBS=8 make build`. Long runs use `nice -n 10`.

## 2. Run the demo

```bash
make demo
```

This runs the ten steps of `docs/evaluation.md` section 2 on fresh directories: configuration D (encryption on, prioritized cleanup), simulated clock, subject S000001. It prints each command and its output, then compares the masked transcript with the locked `tests/e2e/demo.expected` and prints the result. It takes about a second. The script is `scripts/demo.sh`, and `scripts/demo_check.sh` does the comparison.

To try the CLI by hand:

```bash
F="build/src/cli/forgetlsm --db /tmp/d/db --keys /tmp/d/keys --log /tmp/d/log --clock sim"
$F insert --ext S000001 --valid-from 2027-01-01 --retention-until 2027-06-30 --payload '{"field":"cgpa","value":9.2}'
$F describe S000001
$F --help
```

`docs/nosql/operations.md` walks through eight operations (insert, read as of, history, correct, retention, hold, erasure, file check) with real outputs.

## 3. Run the tests

| Command | What it runs |
|---|---|
| `make test` | build, then every ctest except the long T1/T4 profiles: GoogleTest unit tests (T1-T21 short profiles), CLI and demo end-to-end, `fl_bench` small runs, the cleanup burst regression, the bridge API tests, the PostgreSQL catalogue test and the console's Vitest and production build. 266 tests, about 2 minutes. |
| `make t1-full`, `make t4-full` | the long differential (seeds 1-60 x 10,000 operations) and crash (200 SIGKILL runs) profiles |
| `make tsan` | ThreadSanitizer build in `build-tsan/` for the concurrency-sensitive tests |
| `scripts/ci.sh` | what CI runs: RocksDB, a configure with `-Werror`, the build and `make test`'s test set |
| `make ui-test` | Vitest only (100 tests) |

Three ctests report SKIPPED instead of failing when their tools are missing:
- `bridge` needs `bridge/.venv` (section 5);
- `ui` needs `ui/node_modules` (section 6);
- `catalogue` needs the `forgetlsm` PostgreSQL database (section 4).

## 4. PostgreSQL (results catalogue)

PostgreSQL holds statistics about benchmark runs; the engine never uses it. The catalogue has six tables (`analysis/schema.sql`): experiment, configuration, environment, run, erasure_timeline and metric.

One-time setup (needs sudo):

```bash
sudo apt-get install -y postgresql
sudo -u postgres createuser --superuser "$USER"     # lets psql connect as you (peer authentication)
createdb forgetlsm
```

Load the pilot runs (`results/` is not in git; `PILOT_CONFIGS="A B C D" scripts/pilot.sh 1000` and `scripts/pilot.sh 10000` make new ones; A and B take about 10 minutes each because their erasures run to the 600 s limit):

```bash
psql -d forgetlsm -c 'DROP SCHEMA IF EXISTS pilot CASCADE'
python3 analysis/load_catalogue.py --schema pilot --init --experiment PILOT \
    results/pilot/A_1000 results/pilot/B_1000 results/pilot/C_1000 results/pilot/D_1000 results/pilot/D_10000
PGOPTIONS='-c search_path=pilot' psql -d forgetlsm
```

SQL material, generated from the real database:
- `docs/sql/queries.sql`: 12 documented queries; their outputs are in `docs/sql/outputs.txt`. Regenerate with `python3 scripts/sql_run.py queries`.
- `docs/sql/practice.md`: 20 exercises with answers. Regenerate with `python3 scripts/sql_run.py practice`.

## 5. The bridge

The bridge is a FastAPI server that starts one `forgetlsm session` (configuration D, simulated clock) and relays HTTP and WebSocket requests to it. Its API is in `docs/protocol.md`.

```bash
python3 -m venv bridge/.venv
bridge/.venv/bin/pip install -r bridge/requirements.txt         # one time
cd bridge && .venv/bin/python -m forgetlsm_bridge --port 8765   # empties bridge/work first; --keep keeps it
```

Check it: `curl -s localhost:8765/api/state`. Run demo step 1: `curl -s -XPOST localhost:8765/api/demo/1`.

## 6. The console (UI)

The console uses React 18, TypeScript and Vite, with every package inside `ui/`. It is dark by default and has a light theme. Everything it shows comes from the engine through the bridge.

```bash
make ui-install                 # npm ci, one time (Node 18 or newer; developed on Node 22)
cd ui && npm run dev            # http://localhost:5173, proxies /api to the bridge on :8765
```

For the production build: `make ui-build`, then `cd ui && npx vite preview` (http://localhost:4173). The screens are Overview, Timeline, Records, Erasure, Audit chain, Results and Demo. The Demo screen has a presenter mode: → runs the next step, ← goes back, R R restarts, Esc exits. Details are in `docs/ui.md`. To run a live demo, follow `docs/DEMO_CHECKLIST.md`.

Screenshots: `make ui-screens` writes `docs/screens/`. `ui/scripts/review.sh` runs the demo twice through the UI and writes `docs/screens/p19/`. `ui/scripts/record.sh` records the demo video.

## 7. Benchmarks

```bash
python3 scripts/gen_traces.py --preset small --seed 3 --out /tmp/t.jsonl
build/src/bench/fl_bench --trace /tmp/t.jsonl --config D --out /tmp/run_D --threads 3
```

Configurations: A (encryption off, background cleanup), B (on, background), C (off, prioritized), D (on, prioritized). A run directory holds `manifest.json`, `summary.json`, `statistics.json`, `erasure_timeline.csv` and `latency.csv`. The Results screen shows the experiment runs under `results/E1` ... `results/E6`. The experiments are run by `scripts/run_all.py` (conditions in ADR-32, plan in ADR-33; `python3 scripts/exp_status.py` prints the status table), and `python3 scripts/make_figures.py` regenerates F1-F8 and the tables from them.

## Repository map

```
CMakeLists.txt  Makefile  STATUS.md  CLAUDE.md (= AGENTS.md: working rules)
third_party/VERSIONS        pinned RocksDB, OpenSSL, GoogleTest (RocksDB builds into third_party/rocksdb/)
src/engine/                 the engine library: store, keys, values, bitemporal, policy, erasure,
                            key manager (AES-GCM), cleanup scheduler, file check, audit log, clock, stats
src/cli/                    forgetlsm: CLI, serve and session modes
src/bench/                  fl_bench: trace replayer for configurations A-D
tests/                      GoogleTest unit tests (T1-T21), tests/e2e/ script tests, demo.expected
scripts/                    ci.sh, fetch_rocksdb.sh, demo.sh, demo_check.sh, pilot.sh, gen_traces.py,
                            sql_run.py (SQL material), nosql_ops.py (RocksDB operations page)
bridge/                     FastAPI bridge (forgetlsm_bridge/) and its pytest tests
ui/                         React console (src/screens, src/components, src/lib, src/design), scripts/ (screenshots)
analysis/                   PostgreSQL catalogue: schema.sql, load_catalogue.py
docs/                       spec.md, evaluation.md, overview.md, decisions.md, protocol.md, trace-schema.md, ui.md,
                            DEMO_CHECKLIST.md, sql/ (queries, outputs, practice), nosql/ (operations),
                            screens/ (screenshots), design/console.html (the original clickable prototype)
results/                    fl_bench output (not in git)
```

## Limits (from `docs/overview.md`)

- Removal from managed files is not secure erasure of SSD cells, filesystem remnants, swap, backups, replicas or exported data.
- Cryptographic erasure holds only if no other copy of the key or plaintext exists; a software key store gives no hardware guarantee.
- Tokens, timestamps and markers can still be linkable; pseudonymization is not anonymization.
- One protected record postpones the whole subject (one key per subject), and history is deliberately incomplete after erasure.
- Compaction raises write amplification and can raise foreground latency; deadlines are goals, not guarantees.
- The hash chain gives evidence relative to a checkpoint, not against someone who controls both.
- One node, synthetic workloads, laptop hardware.
