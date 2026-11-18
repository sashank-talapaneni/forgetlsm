# ForgetLSM — Project Plan (Overview)

Single-node C++ prototype on RocksDB: bitemporal history of synthetic student/patient records; whole-subject erasure on request (access and key gone at once, bytes removed from managed files by deadline-driven compaction); measures the cost.

Research question: how can an LSM-based bitemporal prototype retain permitted historical information while providing timely, measurable erasure of sensitive versions, and what performance and storage costs does this introduce?

## Deliverables
D1 Prototype: T1–T21 pass in every applicable config from scripts/ci.sh
D2 Demo: scripts/demo.sh runs the ten-step scenario in under five minutes
D3 Benchmark suite: scripts/run_all.sh and scripts/make_figures.py reproduce every result from a fixed seed
D4 Results: overhead and erasure tables filled with measured numbers, limits stated
D5 Related-work note: 1–2 pages, finished in week 2
D6 Final report and presentation material: written from D4; demo rehearsed twice

## Scope
C1 Bitemporal store on RocksDB (half-open intervals, corrections split valid intervals, composite keys)
C2 Four query modes plus history, checked against the reference model
C3 Subject index (opaque token to every record version)
C4 Retention and holds (expiry, SUBJECT/RECORD holds, whole-subject eligibility, postponement with reason and recheck)
C5 Per-subject encryption (AES-256-GCM, key store outside the data column families, key removal)
C6 Erasure state machine (seven steps, durable, restart-safe, ERASED results, erased marker)
C7 Per-subject locking (no new version during or after erasure)
C8 Deadline-ordered cleanup (queue, budget B, flush + CompactRange, optional coalescing)
C9 Managed-file check (SST and WAL scan, snapshot precondition, completion only on pass)
C10 Hash-chained audit log (events, checkpoint, tamper detection)
C11 CLI and local UI (forgetlsm, serve, React screens)
C12 Workloads and benchmarks (seeded traces, fl_bench, four configs, six experiments)
C13 PostgreSQL results catalogue (EXPERIMENT, CONFIGURATION, ENVIRONMENT, RUN, ERASURE_TIMELINE, METRIC loaded from CSVs; RocksDB stays the system of record)

Stretch (only after core freeze end of week 9 and all exit checks met): S1 Merkle inclusion proofs; S2 independently anchored checkpoints; S3 one public dataset as illustration.
Out of scope: distributed replication, production key management, jurisdiction-specific legal rules, general SQL, custom compaction picker, certified SSD sanitization, backups/replicas/exported copies, performance comparison against PostgreSQL, more than one subject per record.

## Limits that stay in the write-up
- Removal from managed files is not secure erasure of SSD cells, filesystem remnants, swap, backups, replicas or exported data.
- Cryptographic erasure holds only if no other copy of the key or plaintext exists; software key store gives no hardware guarantee.
- Tokens, timestamps and markers can still be linkable; pseudonymization is not anonymization.
- One protected record postpones the whole subject (one key per subject).
- History is deliberately incomplete after erasure.
- Compaction raises write amplification and can raise foreground latency; deadlines are goals, not guarantees.
- The hash chain gives evidence relative to a checkpoint, not against someone who controls both.
- Synthetic workloads do not represent real systems.

## Roadmap (week 1 starts Monday 2 Nov 2026; shift all dates if the real start differs)
Gate 1 (29 Nov): T1–T4, T15. Gate 2 (13 Dec): retention, key removal, restart-safe blocking tests. Gate 3 (27 Dec): crash recovery and file-check tests. Core freeze after week 9. Gate 4 (17 Jan): every experiment cell has three valid runs.

| Wk | Dates | Built | Exit check |
|1|2–8 Nov|Repo skeleton, build and CI, pinned RocksDB/OpenSSL, key encoding for every CF, trace schema, related-work reading|CI passes; Design spec D1–D22 read and agreed|
|2|9–15 Nov|RocksDB wrapper (four CFs, options, stats hooks, Clock); reference model with all query modes and correction algorithm; differential harness; related-work note|Reference model passes T2; wrapper reads/writes all CFs; note done|
|3|16–22 Nov|insert_record and correct in one WriteBatch with index entries; read modes and history; random operation generator|T2 passes on the engine|
|4|23–29 Nov|Subject locks, commit mutex, failpoints, crash test; subject registry; retention and erasure state structures; trace replayer|Gate 1: T1, T2, T3, T4, T15|
|5|30 Nov–6 Dec|Erasure check in every read/write path with ERASED; eligibility engine, holds, postponement, recheck timer; request persistence, steps 1–3|T5, T6, T16|
|6|7–13 Dec|Tombstone batch and marker; recovery of steps 1–5; Key Manager; config flags A–D|Gate 2: T5–T10, T16, T18 (T8 up to step 5)|
|7|14–20 Dec|Cleanup scheduler; audit log with chain, checkpoint, verification; events wired into steps 1–7|T14, T19, T20|
|8|21–27 Dec|File check; background polling for A and B; statistics export; fl_bench; trace generator; environment manifest|Gate 3: T8 complete, T11, T12, T13, T17; fl_bench replays small trace in A–D|
|9|28 Dec–3 Jan|CLI and serve; UI screens 1 and 2; demo script; PostgreSQL schema and loader; pilot runs; workload table frozen; run-all|Core freeze (3 Jan): T1–T21 pass, demo runs, workload frozen|
|10|4–10 Jan|Run E1–E6; analysis scripts F1–F8|First complete results E1–E3|
|11|11–17 Jan|Rerun invalid cells; overhead and erasure tables; write-up draft; stretch only if all checks met|Gate 4: every cell 3 valid runs; one command produces F1–F8|
|12|18–24 Jan|Final report and presentation; demo rehearsed twice; tag v1.0; clean-checkout test|D1–D6 delivered|

Cut order if slipping: stretch, UI screen 3 and polish (CLI stays), E4 reduced, E6, coalescing part of E3. Never cut T1–T21, E1, E2, file check, audit log.
