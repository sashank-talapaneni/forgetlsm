# Evaluation and tests
This tab defines when the prototype is correct, what the demo shows, and exactly how the measurements are taken. Every test is automated, runs from `scripts/ci.sh`, and must pass in all four configurations (A–D, section 3) unless its row says otherwise. The Covers column uses the core item numbers C1–C12 from the Overview tab.
## 1. Correctness tests
| ID | Test | Method | Passes when | Covers |
| T1 | Interval boundaries | Differential test against the reference model: seeds 1–100, 10,000 random insert and correct operations each; after every 100 operations query every record at v and k equal to each interval's start − 1, start, end − 1 and end | Every result equals the model's | C1, C2 |
| T2 | Worked example | Insert 9.2 on Jan 1; correct on Mar 10 as in Design spec section 4 | The version table equals the three-row table; (v = Mar 5, k = Mar 6) gives 9.2; (v = Mar 5, k = Mar 11) gives 9.5 | C1, C2 |
| T3 | Invariants | Random sequences with overlapping, nested, adjacent and identical corrections; check I1–I4 after every operation | No violation | C1 |
| T4 | Atomic commit | SIGKILL the process at random points during corrections (200 runs), reopen, check I1–I4 | No violation; each correction is entirely present or entirely absent | C1 |
| T5 | Postponement and recheck | Request erasure with active retention; with a hold only; advance the clock to retention_until − 1 and to retention_until; release the hold | POSTPONED with the correct reasons; key file still present and reads still succeed; authorized on exactly the retention_until day and on release_hold | C4, C6 |
| T6 | Whole-subject rule | Subject with two records, one still in retention | Whole subject postponed; no version, key or index entry changes | C4 |
| T7 | Query suppression | After ACCESS_BLOCKED run every read operation, for dates before and after the erasure, by external ID and by token, plus raw scans through the CLI and the UI; repeat after a restart | Every call returns ERASED or NOT_FOUND exactly as Design spec section 3 says; none returns payload bytes | C6 |
| T8 | Crash recovery | Kill the process at each of the seven failpoints, reopen | The request reaches COMPLETED; no read returns payload after step 3; the log verifies and holds every event type for the request (recovery appends any missing event with details recovered = true; after a restart past step 5, CLEANUP_COMPLETED records external_id_checked = false) | C6 |
| T9 | Concurrent writers | Eight threads insert and correct on the subject while its erasure runs | Every write after the block returns SUBJECT_ERASING; the versions found by a scan just before step 5 equal the versions acknowledged before the block | C7 |
| T10 | Key removal (B and D) | After step 4, look for the key file and call the key lookup | File absent, lookup fails, cache empty, and a ciphertext copy captured earlier cannot be decrypted | C5 |
| T11 | Cleanup verified | Erase a subject carrying a canary or ciphertext fingerprint through to COMPLETED (A and B under continuing traffic), then search every file in the database directory | Zero hits in every SST and WAL file | C8, C9 |
| T12 | Failed cleanup is visible | A failpoint skips the compaction, then run the file check | Check fails with SST_HITS or WAL_HITS; state stays CLEANUP_PENDING; CLEANUP_CHECK_FAILED is logged | C9 |
| T13 | Snapshot blocks completion | Hold a RocksDB snapshot during cleanup, then release it | SNAPSHOT_OPEN while held; passes after release | C9 |
| T14 | Audit tampering | Verify an untouched log; then edit one byte, delete a middle event, swap two events, truncate the tail, append a forged event | Untouched: OK. Each tamper reports the matching reason from Design spec section 8 and the right first bad seq | C10 |
| T15 | Determinism | Replay one trace with one seed twice through the test harness's replayer (the same code fl_bench reuses) | Identical read outputs and request states | C12 |
| T16 | Retention boundary | Simulated clock at retention_until − 1 day and at retention_until | Postponed the day before, authorized on the day | C4 |
| T17 | Marker content | After COMPLETED, dump every column family and the audit log | The M entry has exactly the four D11 fields; the external ID and record_ids appear nowhere; the token appears only in X, Q, M entries and log events | C6 |
| T18 | Re-registration | Insert with the same external ID after erasure | New token and key; the old token still answers ERASED; new data readable | C1, C6 |
| T19 | Scheduler order and budget (C and D) | Enqueue jobs with deadlines d1 < d2 < d3 and one tie, budget 1 then 2; record start order and concurrency | Earliest deadline first, ties by older authorized_at; never more than B jobs running | C8 |
| T20 | Coalescing rule (C and D) | Flag on; queue two jobs with deadlines 2 s apart, once with span below and once above 128 MiB | One merged CompactRange below the limit; separate jobs above it | C8 |
| T21 | Demo pause option (all configs) | Request erasure with stop_after=block; restart the engine; query; then resume_erasure | State stays ACCESS_BLOCKED across the restart, reads return ERASED, writes SUBJECT_ERASING, the key file is still present; after resume the sequence reaches COMPLETED | C6 |
## 2. Demo script
`scripts/demo.sh` runs this scenario end to end on fresh directories with configuration D and the simulated clock, in under five minutes, printing each result and updating the UI. It uses one synthetic student, S000001.
| Step | Action | Expected result |
| 1 | Clock 2027-01-01. Insert a CGPA record (9.2, valid from 2027-01-01, retention_until 2027-06-30) and an advisory-note record (retention_until 2027-03-31) | Timeline shows one version for the CGPA record |
| 2 | Advance to 2027-03-10. Correct CGPA to 9.5 effective 2027-03-01 | Timeline shows the three versions of Design spec section 4 |
| 3 | Query (v = 2027-03-05, k = 2027-03-06) and (v = 2027-03-05, k = 2027-03-11) | 9.2, then 9.5 |
| 4 | Advance to 2027-03-15. Request erasure | POSTPONED: RETENTION_ACTIVE on the CGPA record, recheck_day 2027-06-30; key file present; reads still work |
| 5 | Advance to 2027-06-01. Place a SUBJECT hold. Advance to 2027-07-01 | Still POSTPONED: now HOLD_ACTIVE, because retention has expired |
| 6 | Release the hold | AUTHORIZED, then ACCESS_BLOCKED within the same instant; erasure panel shows both timestamps |
| 7 | Repeat the step 3 queries, then try a correction, then restart the engine and repeat the queries | ERASED for every query (the erasure was started with --stop-after block, so the tombstone has not run); the correction returns SUBJECT_ERASING; unchanged after the restart |
| 8 | Compare the key directory listing taken at demo step 4 with a listing now | Run erase resume first; key file present, then gone (KEY_REMOVED) |
| 9 | Run inspect-files, let the scheduler run the cleanup job, show the cleanup job's own file check from its CLEANUP_COMPLETED event, then run inspect-files again | Hits drop from a positive number (before cleanup) to 0 in the cleanup job's own check; state COMPLETED; inspect-files after COMPLETED may report WAL hits, because the request's own Q, X and M entries legitimately contain the token (Design spec section 7), and an on-screen note says so; the panel prints access-removal latency and managed-file erasure latency (ADR-21) |
| 10 | Run verify-log; flip one byte in the log file; run verify-log again | OK, then HASH_MISMATCH at the edited event's seq |
## 3. Experiments
Four configurations run the same binary, trace, engine options and hardware. They differ only by two flags (D19).
| Config | Encryption | Cleanup | Erasure steps run | What it isolates |
| A | off | background | 1–3, 5; step 6 polls | Baseline: temporal store with ordinary deletion |
| B | on | background | 1–5; step 6 polls | Added cost of per-subject encryption |
| C | off | prioritized | 1–3, 5–7 | Added cost and benefit of deadline-driven cleanup |
| D | on | prioritized | 1–7 | Full ForgetLSM |
| ID | Question | Varies | Measures | Configs |
| E1 | What do the mechanisms cost normal operations? | Configuration only; no erasure during the measured phase | Read, write and historical-query latency; write and space amplification | A–D |
| E2 | How does erasure latency change with the number of requests? | Erasure fraction 0.1%, 1%, 5%, 10% of subjects, issued as one burst | Access-removal and managed-file latency (censored runs flagged); throughput; compaction overhead | A–D |
| E3 | How do deadline, budget and coalescing change cleanup? | D_cleanup 1 s, 5 s, 30 s; B 1, 2, 4; coalescing off, on (one factor at a time) | Managed-file latency; deadline misses; write amplification; foreground p95 | C, D |
| E4 | How does data size matter? | Subjects 1,000 / 10,000 / 100,000; versions per record 1 / 4 / 16 (one at a time) | All metrics | A–D |
| E5 | What does cleanup do to foreground traffic? | Burst of 5% erasures versus no burst | Read and write p95 and p99 per 1-second window around the burst | A–D |
| E6 | What do history and tombstones do to historical queries? | Versions per record 1 / 4 / 16; before versus after the burst | Historical-query latency | A–D |
Hypotheses to test, not claims; every result is reported whichever way it falls: H1, encryption adds a roughly constant per-operation cost. H2, prioritized cleanup shortens managed-file latency versus background cleanup but raises write amplification and foreground p95 during the burst. H3, background cleanup can take very long or never pass when traffic is too low to rotate the WAL. H4, range tombstones raise historical-query latency until compaction removes them.
Workload parameters. Defaults are used unless an experiment sweeps the factor.
| Factor | Default | Swept values |
| Subjects | 10,000 | 1,000; 100,000 |
| Records per subject | 3 | fixed |
| Versions per record | 4 operations (one insert, three corrections); each correction adds up to three stored versions | 1; 16 |
| Payload size | 256 bytes | fixed |
| policy_class mix | 50% education, 50% healthcare | fixed |
| Correction delay | Transaction time is 1–365 simulated days after the valid day corrected, uniform | fixed |
| Foreground threads | 4, closed loop | fixed |
| Foreground mix | 90% reads, 10% writes. Reads: 50% read_current, 20% read_valid_at, 10% read_known_at, 20% read_bitemporal. Writes: corrections of random existing records. Subjects chosen uniformly | fixed |
| Phases | Load (not measured), warm-up 20,000 operations, measured 200,000 operations | fixed |
| Erasure fraction | 5% of subjects, requested as one burst at measured operation 100,000 | 0.1%; 1%; 10% |
| Retention state at request | Every target is already eligible, so latency is not mixed with postponement (postponement is covered by T5); the generator sets every retention_until on or before the clock day of the burst | fixed |
| D_cleanup | 5 s | 1 s; 30 s |
| Compaction budget B | 1 | 2; 4 |
| Coalescing | off | on |
| Timeout T_max | 10 minutes after the last request | fixed |
| Repetitions | 3 runs, fresh directories, same trace | fixed |
| Correction shape | valid_from uniform within the record's valid span so far; valid_to = open end | fixed |
| Simulated clock | Load phase: each correction's transaction day is its delay after the valid day it fixes. Measured phase: plus 1 day every 10,000 operations | fixed |
A pilot in week 9 runs configuration D at every size. If a single run exceeds 30 minutes, or the default dataset does not span at least three LSM levels, adjust the subject counts or the engine size options, write the final values into this table by the end of week 9 and freeze them.
## 4. Measurement protocol
Environment. All measured runs use one designated machine, plugged in, in performance power mode, with no other heavy process. On WSL2 the database lives on the Linux ext4 filesystem, never under /mnt/c. Every run writes an environment manifest: CPU model and cores, RAM, SSD model, OS and kernel, compiler and flags, RocksDB and OpenSSL versions, git commit hash, trace file hash and seed.
Pinned RocksDB options (every column family, every configuration, recorded in the manifest):
| Option | Value |
| write_buffer_size, max_write_buffer_number | 4 MiB, 2 |
| target_file_size_base | 4 MiB |
| max_bytes_for_level_base, multiplier | 16 MiB, 10 |
| level0_file_num_compaction_trigger | 4 |
| Compression (SST and WAL) | none |
| Block cache, bloom filter | 64 MiB, 10 bits per key |
| max_background_jobs | 4 |
| WAL | enabled; WriteOptions.sync = false for ordinary writes, true for erasure state writes and audit appends |
| Direct I/O, rate limiter | off, none |
| Statistics | enabled |
The small buffer and level sizes make the default dataset (120,000 operations, about 300,000 stored versions, roughly 100–120 MB) span levels L0 to L2; the week 9 pilot confirms this.
Run procedure.
- Create fresh database, key and log directories.
- Load phase (not measured), then flush and wait until compaction is idle.
- Warm-up of 20,000 operations, then the measured phase of 200,000 operations.
- At measured operation 100,000, issue the erasure burst (E2–E6).
- After the last operation, keep observing until every request is COMPLETED or T_max passes.
- Write the statistics, the file listing by type and size, and the timelines; delete the directories.
Between runs call sync and drop the page cache if permitted; otherwise note that in the manifest.
Timing. Every call is timed with std::chrono::steady_clock and written as one CSV row (seq, thread, op, start in microseconds, latency in microseconds, status). The erasure timeline records t_request, t_authorized, t_blocked (after the durable write returns), t_key_removed (after the directory fsync), t_tombstoned and t_clean (the file check passed).
Censoring. A request with no pass by T_max is censored. Latency percentiles are computed over completed requests and labelled “of completed”. If fewer than half the requests complete, the cell is reported as “> T_max” instead of a median.
Repetition and validity. Three runs per cell. Report the median of the per-run statistics and the minimum–maximum range. A run is invalid and is repeated if any operation returns an unexpected status or the manifest differs from the other runs of the cell. No outliers are removed.
## 5. Metrics, figures and analysis
Time windows: baseline = measured operations before the burst; burst = from the first request until the last is COMPLETED (or T_max); after = the rest. Latency metrics are reported per window.
| Metric | Definition |
| Block latency | t_blocked − t_authorized |
| Access-removal latency | t_key_removed (B, D) or t_blocked (A, C), minus t_authorized |
| Managed-file erasure latency | t_clean − t_authorized; censored at T_max |
| Read latency | Median, p95, p99 of read_current |
| Write latency | Median, p95, p99 of correct |
| Historical-query latency | Median, p95, p99 of read_valid_at, read_known_at and read_bitemporal, reported separately |
| Write amplification | (flush bytes + compaction bytes written + WAL bytes written) ÷ logical bytes written, from RocksDB statistics; logical bytes = key plus value sizes of every insert and correct before encryption |
| Space amplification | Total size of SST and WAL files in the database directory ÷ key plus value sizes of live, non-erased versions; sampled at burst start and at the end of observation |
| Compaction overhead | Compaction bytes read and written, compaction time, and the change in foreground p95 versus the baseline window |
| Erasure throughput | Completed requests ÷ (last t_clean − first t_request), only when all requests completed |
| Deadline misses | DEADLINE_MISSED events ÷ requests (C, D) |
| Completion fraction | Requests COMPLETED by T_max ÷ requests |
| Figure | Experiment | Shows |
| F1 | E1 | Read, write and historical-query latency by configuration, median with min–max |
| F2 | E2 | CDF of managed-file latency per configuration at 5% erasure |
| F3 | E2 | Managed-file latency versus erasure fraction, one line per configuration |
| F4 | E3 | Managed-file latency and foreground p95 versus budget and deadline |
| F5 | E1, E2 | Write and space amplification by configuration |
| F6 | E5 | Foreground p95 per 1-second window around the burst, one line per configuration |
| F7 | E6 | Historical-query latency versus versions per record, before and after the burst |
| F8 | E4 | Metrics versus subject count and versions per record |
`scripts/run_all.sh` runs every cell and writes `results/`; `scripts/make_figures.py` produces F1–F8 and the tables from it.
Analysis plan. The research question is answered with two outputs. First, an overhead table: for each metric, B, C and D divided by A with the min–max range across runs. Second, an erasure table: for each configuration, block, access-removal and managed-file latency (with completion fraction) beside what it cost (write amplification and the foreground p95 change). Every claim is stated with its limits: one node, synthetic data, laptop hardware, managed files only.