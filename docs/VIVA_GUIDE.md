# ForgetLSM viva guide

A study guide for presenting and defending ForgetLSM. Every number here comes from the repository: the 86 clean experiment runs (`docs/report/tables/`, `STATUS.md` "Experiment status", the PostgreSQL schema `experiments`), the decisions log (`docs/decisions.md`, cited as ADR-n) and the spec (`docs/spec.md`). If a number is not here, do not guess it in the viva. Say "I would have to check the results table".

Measured binary: commit 08b406a, seed 42, RocksDB v10.6.2, OpenSSL 3.0.13, Ubuntu 24.04, 3 CPUs, turbo off. Test suite: `make test` 266/266.

---

## 1. Introduction: what this project is, from scratch

**Data and storage.** A program that keeps data, such as a college's student records, needs a *database*. A database is software that stores data on disk and answers questions about it. Inside every database there is a *storage engine*. The storage engine is the part that decides how bytes are laid out in files and how they are found again.

**Key-value store.** The simplest storage engine is a *key-value store*. You give it a *key* (a name, like `student 42 / CGPA`) and a *value* (the data, like `9.2`), and it keeps them. Later you ask for the key and get the value back. We use **RocksDB**, a widely used open-source key-value store from Meta. It is a C++ library, so it runs inside our own program.

**LSM tree.** RocksDB is built as an *LSM tree* (Log-Structured Merge tree). That design is fast for writes because it never changes old data in place. Instead:
1. Every write is first appended to a *WAL* (write-ahead log), a file kept so nothing is lost if the machine crashes.
2. The write also goes into a *memtable*, a sorted table in memory.
3. When the memtable is full it is *flushed*: written to disk as an *SST file* (sorted string table). An SST file is never changed after it is written.
4. In the background, *compaction* merges SST files into larger ones, level by level (L0, L1, L2 ...). While it merges, it throws away old versions and deleted keys.

**Deletion in an LSM tree.** Because files are never edited, a delete cannot remove anything at once. It writes a *tombstone*, a small marker that says "this key is deleted". Reads see the tombstone and pretend the key is gone. The old bytes stay in older SST files and in the WAL until compaction happens to merge those files and drop both the old value and the tombstone. Nobody controls when that happens.

**Why this matters: the right to erasure.** Data protection laws give people the right to ask an organisation to delete their personal data. Examples are GDPR Article 17 in Europe and India's Digital Personal Data Protection Act, 2023. The person whose data it is is called the *data subject*. But other rules say some records must be *kept* for a time (*retention*). A court or an investigation can also order that data be frozen (a *legal hold*). So a real system has to say "not yet" sometimes, and "now, completely" at other times.

**Auditable records and history.** Records like grades or medical notes are also corrected over time. An auditor may ask: "What was the CGPA on 5 March, as the college knew it on 6 March?" To answer that, the system must keep *history*, not just the latest value. A database that keeps two time lines per fact is called *bitemporal* (explained in section 3).

**What ForgetLSM is.** ForgetLSM is a storage engine we built on top of RocksDB that does all of this together:
- it keeps full bitemporal history of each record,
- it knows each record's retention date and any legal holds,
- it accepts erasure requests and postpones them until the law allows erasure,
- when erasure is allowed, it blocks access at once, destroys the subject's encryption key, and then forces RocksDB to physically remove the bytes from its files,
- it checks the files to prove the bytes are gone, and
- it writes every step into a tamper-evident audit log.

**What we built around it.** The engine is C++17 in `src/engine/`. One command-line program, `forgetlsm`, exposes it. A benchmark driver, `fl_bench`, measures it. A FastAPI *bridge* (a small Python web server) connects a React web *console* to the engine. Python scripts generate workloads, run the experiments and draw figures F1-F8. A PostgreSQL *catalogue* stores the results so they can be queried with SQL.

**How we checked it.** 21 correctness tests (T1-T21) cover the design. They include crash tests that kill the process at every step. A ten-step demo (`make demo`) is checked byte for byte against a locked expected output. Six experiments (E1-E6) measure the cost and the speed of erasure in four configurations (A-D).

The rest of this guide starts with the core difficulty: why "deleted" data is still there.

---

## 2. The problem in one paragraph

In RocksDB, a delete does not remove data. It adds a tombstone. The old value stays in older SST files, and it may also still be in the WAL, until a compaction happens to merge those exact files down to the bottom level. Compaction is triggered by size thresholds, not by deadlines or by the law. With little write traffic it may never run on the files that hold the data. Our measurements show this directly. In configurations A and B, which use ordinary deletion and let RocksDB compact on its own schedule, **0 of 500** erased subjects were clean in the files after the full 600-second timeout (E2, 5%). So "deleted" in the API can mean "still readable with a file viewer" for an unknown time. ForgetLSM separates two goals and measures both. *Access removal* means nobody can read the data through the engine. *Managed-file erasure* means the bytes are gone from the live SST and WAL files.

---

## 3. The design in one page

**Bitemporal records.** Every stored *version* of a record has two time intervals:
- *Valid time*: when the fact was true in the real world. These are calendar days, stored as int32 days since 1970-01-01.
- *Transaction time*: when the database knew it. This is in microseconds from an injected clock and always increases.
- Both are *half-open* intervals [start, end): the start is included, the end is not. An open end is the maximum value.
- A query (v, k) returns the version with valid_start ≤ v < valid_end and tx_start ≤ k < tx_end.
- A *correction* never overwrites. It closes the old version's transaction interval and writes new versions, all in one *WriteBatch* (an atomic group of writes: all or nothing). Worked example (spec §4, test T2, demo steps 1-3): CGPA 9.2 from 1 Jan, corrected on 10 Mar to 9.5 effective 1 Mar, gives three versions. Query (v 5 Mar, k 6 Mar) gives 9.2. Query (v 5 Mar, k 11 Mar) gives 9.5.

**Retention.** Each record has a `retention_until` day. Retention is active while today < retention_until. While any record of a subject is in retention, the whole subject cannot be erased.

**Holds.** A hold has scope SUBJECT or RECORD and lasts until it is released. Any active hold blocks erasure of the whole subject.

**Eligibility and postponement.** An erasure request is *POSTPONED* with every blocker listed: RETENTION_ACTIVE (with the record and date) and/or HOLD_ACTIVE (with the hold id). It also gets a `recheck_day`. When the blockers go away, the request is authorized automatically, with no resubmission. From authorization on, writes, new holds and retention changes are refused with SUBJECT_ERASING, so nothing can change under a running erasure.

**Per-subject encryption (crypto-erasure).**
- Each subject (person) gets a random 128-bit *token* (a pseudonym) and one AES-256 key.
- *AES-256-GCM* is a standard cipher that encrypts and also detects tampering. We use OpenSSL with a fresh 96-bit nonce per payload. The associated data is token‖record_id‖version_id, so a ciphertext cannot be moved to another record.
- Only the payload is encrypted. Keys and time intervals stay plain so scans and compaction still work.
- Keys live as one 32-byte file per subject, in a directory *outside* RocksDB.
- Removing a key means: overwrite it with zeros, fsync, unlink, fsync the directory.
- Once the key is gone, any ciphertext still sitting in old files is unreadable. That is *crypto-erasure*.

**Deadline-driven cleanup.** In prioritized mode, every authorized erasure gets a cleanup deadline (default 5 s).
- A scheduler runs jobs in *earliest-deadline-first* (EDF) order, with at most B jobs at once (B = budget, default 1).
- Each job flushes all column families. It then calls `CompactRange` with `bottommost_level_compaction = kForce` over the subject's key ranges, so RocksDB rewrites those files and drops the tombstones.
- Optional *coalescing* merges jobs whose deadlines are within 5 s into one compaction, if the span is at most 128 MiB.
- A late job logs DEADLINE_MISSED. The deadline is a goal, not a guarantee.

**File check.** A request is COMPLETED only when a file check passes. The check reads every live SST file that overlaps the subject's ranges (with RocksDB's `SstFileReader`) and scans the WAL bytes for the token and the external ID. Any entry, tombstone or range-deletion endpoint is a "hit". The check needs 0 hits, and it refuses to run while a snapshot is open (SNAPSHOT_OPEN).

**Audit log with a hash chain.**
- The audit log is an append-only file of JSON lines, outside RocksDB, with one fsync per event.
- Each event stores hash = SHA-256(previous hash ‖ canonical event bytes). The first "previous hash" is 32 zero bytes.
- Editing any event changes its hash and breaks every link after it.
- A checkpoint file (last seq, last hash) is kept in a separate directory, so cutting off the end of the log is also detected.
- `verify-log` answers OK or one of HASH_MISMATCH, CHAIN_BREAK, SEQ_GAP, CHECKPOINT_MISMATCH, MALFORMED, with the sequence number.
- The log never holds the external ID or record ids (test T17).

**How the pieces fit.** RocksDB holds four *column families* (separate key spaces): `versions` (the data), `subject_index` (external ID → token, and counts), `policy_state` (retention, holds, requests, blocked marker) and `audit_meta` (the erased marker). All keys start with the token, so one subject's data sits in a few contiguous key ranges. That is what makes a targeted `DeleteRange` and `CompactRange` possible. Policy decides *when* erasure may happen. The blocked marker and the key removal decide *who can read*. Cleanup and the file check decide *what is left in the files*. The audit log records *proof of each step*. Each subject has its own lock, and erasure steps 2 and 3 run under that subject's exclusive lock, so no read can see a half-erased subject.

---

## 4. The seven erasure steps

States: REQUESTED → POSTPONED or AUTHORIZED → ACCESS_BLOCKED → KEY_REMOVED → CLEANUP_PENDING → COMPLETED. Every step is a durable synchronous write plus an audit event. Every step is *idempotent* (safe to repeat), and recovery on restart resumes at the next unfinished step. Test T8 kills the process at each of 14 failpoints, twice each, and checks this.

1. **REQUESTED.** Save the request (the Q entry) to disk. Event ERASURE_REQUESTED.
2. **POSTPONED or AUTHORIZED.** Under the subject's exclusive lock, check retention and holds. If blocked, store the reasons and the recheck day. If eligible, set authorized_at and the cleanup deadline.
3. **ACCESS_BLOCKED.** In the same lock hold, write the X (blocked) marker in one batch and drop the subject from every cache. From now on every read returns ERASED.
4. **KEY_REMOVED.** Zero, fsync and delete the key file, then fsync the directory. In A and C there is no key, so the step is logged as KEY_REMOVAL_SKIPPED.
5. **CLEANUP_PENDING (tombstone).** One atomic batch: DeleteRange over the subject's data, holds and retention; delete the external-ID mapping; write the M marker (token, request_id, erased_at, versions_erased only). After this, reads by external ID return NOT_FOUND, and only `token-status` still answers ERASED.
6. **Cleanup.** In C and D the scheduler runs the flush plus forced compaction job. In A and B nothing is forced, and the engine just polls the file check once per second.
7. **COMPLETED.** The file check passes with 0 hits. A failed check is logged (CLEANUP_CHECK_FAILED) and retried after 1 s. After 10 failed attempts the request is flagged NEEDS_ATTENTION.

**CANCELLED** (ADR-11). `erase cancel` works only on a POSTPONED request, which is the only state where nothing has been destroyed yet. It moves the request to a terminal CANCELLED state, records cancelled_at and logs ERASURE_CANCELLED. Requests that are REQUESTED, AUTHORIZED or later, or already CANCELLED, return NOT_CANCELLABLE. A new erasure request for the same subject later creates a new request. After authorization there is no undo, by design.

**Demo pause** (ADR-1). `erase request --stop-after block` stores a durable flag. The sequence stops at ACCESS_BLOCKED, even across a restart, and `erase resume` continues with steps 4-7. Only the demo uses it.

---

## 5. Configurations A to D and what the results show

All four configurations use the same binary, trace, RocksDB options and machine. Only two flags differ: encryption and cleanup mode. Numbers are medians over 3 runs, except the single A and B erasure runs. 10,000 subjects, 4 operations per record.

| Config | Encryption | Cleanup | Meaning |
|---|---|---|---|
| A | off | background | Baseline: temporal store with ordinary deletion |
| B | on | background | Adds crypto-erasure only |
| C | off | prioritized | Adds deadline-driven forced compaction only |
| D | on | prioritized | Full ForgetLSM |

**Normal operations, no erasure (E1, overhead table):**

| Metric | A | B | C | D |
|---|---|---|---|---|
| read_current p95 | 47 µs | 86 µs (1.83× A) | 49 µs (1.04×) | 88 µs (1.87×) |
| correct p95 | 92 µs | 147 µs (1.60×) | 95 µs (1.03×) | 152 µs (1.65×) |
| write amplification | 15.58 | 15.62 | 15.67 | 15.58 |
| replay time | 9.3 s | 4.22× A | 1.03× A | 4.21× A |

**Erasure burst, 5% of subjects = 500 requests at once (E2, erasure table):**

| | A | B | C | D |
|---|---|---|---|---|
| Completed by T_max (600 s) | 0/500 (1 run) | 0/500 (1 run) | 500/500 ×3 | 500/500 ×3 |
| Block latency | 4.71 ms | 4.63 ms | 4.99 ms | 5.19 ms |
| Access-removal latency | 4.71 ms | 12.6 ms | 4.99 ms | 13.4 ms |
| Managed-file latency | 1 run, pending at the timeout | 1 run, pending at the timeout | 11.8 s | 12.4 s |
| Write amplification | 15.54 | 15.54 | 80.03 | 84.57 |
| read_current p95, burst ÷ before | 1.31× | 1.21× | 0.86× | 1.07× |

What each configuration shows:
- **A**: cheapest, and access is blocked in about 5 ms. But the bytes never left the files within 600 s: 0 of 500 clean. This is the problem from section 2, measured.
- **B**: encryption costs about 1.8× on read p95 and 1.6× on correct p95, with no change in write amplification. Access removal now includes the key destruction (12.6 ms). The old ciphertext is unreadable without the key, but the encrypted bytes and the token still sit in the files: still 0 of 500 clean by the file check.
- **C**: forced compaction costs nothing on normal operations (about 1.03-1.04×). It makes every erasure clean in the files, median 11.8 s from authorization, at the price of write amplification 80 instead of 15.5.
- **D**: both benefits and both costs: about 1.87× read p95, 500/500 clean in 12.4 s, write amplification 84.6.
- Why encryption is expensive here (measured, STATUS "Prompt 20 pre-check"): the first insert of each subject creates and fsyncs a key file (median 3,552 µs against 29 µs for later inserts), and a read decrypts every stored version of a record before filtering by time (about 1.3 µs per decrypt). That second point is a known optimisation we did not make, because the core was frozen.

---

## 6. Experiments E1 to E6

The default workload has 10,000 subjects, 3 records each and 4 operations per record. There is a warm-up of 20,000 operations, then 200,000 measured operations (90% reads, 10% corrections). The burst comes at measured operation 100,000, and the timeout T_max is 600 s after the last request. 86 clean runs in total. A run was *superseded* (kept, but not used) if other programs used more than 0.05 core during it, or if it ran before the fixed conditions were in place; 54 runs were superseded.

**E1: what do the mechanisms cost normal operations?** Encryption (B, D) adds about 1.8-1.9× on read p95 and 1.6-1.65× on correct p95, and about 4.2× replay time. Prioritized cleanup alone (C) adds about 3-4%. Write amplification is unchanged (about 15.6) in every configuration, because nothing is erased. Hypothesis H1 said "roughly constant per-operation cost". The cost is real but not constant: it grows with versions per record (see E6).

**E2: how does erasure latency change with the number of requests?** C and D only, because A and B never complete (H3 supported).

| Erasure fraction (requests) | C managed-file | D managed-file | C WA | D WA | C / D throughput |
|---|---|---|---|---|---|
| 0.1% (10) | 1.2 s | 1.2 s | 21.08 | 22.58 | 3.1 / 2.1 req/s |
| 1% (100) | 3.9 s | 4.9 s | 34.59 | 39.41 | 15.3 / 12.4 req/s |
| 5% (500) | 11.8 s | 12.4 s | 80.03 | 84.57 | 19.9 / 18.8 req/s |
| 10% (1,000) | 22.4 s | 24.0 s | 139.12 | 152.62 | 20.4 / 19.2 req/s |

Latency and write amplification grow with the burst size. Throughput levels off near 20 requests per second, so above 1% the cleanup is the bottleneck. With the 5 s deadline, deadline misses were 0% at 0.1%, 0% (C) and 50% (D) at 1%, and about 99% at 5% and 10%. During the burst, correct p95 rose (D: 159 µs at 0.1%, 924 µs at 5%).

**E3: deadline, budget and coalescing (C and D, 5% burst, one factor at a time):**

| Variant | C managed-file | D managed-file | C WA | D WA | C / D deadline misses |
|---|---|---|---|---|---|
| default (5 s, B 1, off) | 11.8 s | 12.4 s | 80.03 | 84.57 | 99% / 99% |
| deadline 1 s | 11.8 s | 12.7 s | 80.45 | 84.29 | 99.6% / 99.6% |
| deadline 30 s | 11.1 s | 11.5 s | 82.13 | 84.48 | 0% / 0% |
| budget 2 | 11.5 s | 11.6 s | 123.43 | 134.84 | 98% / 97% |
| budget 4 | 11.2 s | 12.1 s | 146.93 | 154.09 | 99% / 99% |
| coalescing on | 6.5 s | 6.4 s | 47.80 | 44.29 | 84% / 81% |

Findings:
- The deadline does not speed anything up. All requests get the same deadline length, so EDF order is the same as arrival order. A longer deadline only turns misses into hits.
- A larger budget barely changes latency but raises write amplification a lot (80 to 147 in C). Our likely explanation, which we did not isolate by measurement: concurrent forced compactions rewrite overlapping files, and all of them share a 3-CPU quota.
- Coalescing is the one change that helps: it roughly halves both latency (11.8 to 6.5 s in C) and write amplification (80 to 48).
- Foreground read p95 stays within 46-55 µs (C) and 91-99 µs (D) across the variants.
- H2 is supported: prioritized cleanup is far faster than background cleanup, but it costs write amplification.

**E4: how much does data size matter?** 100,000 subjects was deferred (ADR-33).
- Subjects 1,000 against 10,000 (5% each, so 50 against 500 requests): C 1.3 s against 11.8 s; D 1.5 s against 12.4 s; WA C 38.74 against 80.03.
- Versions 1 / 4 / 16 (10,000 subjects): C managed-file 10.7 / 11.8 / 14.7 s, D 11.1 / 12.4 / 15.7 s. Read p95 C 32 / 51 / 95 µs, D 55 / 92 / 201 µs.
- Write amplification falls as versions rise (C 125.40 / 80.03 / 53.21). Likely reason: more logical bytes written in the denominator for a similar number of forced compactions.
- One oddity to admit: D at 1,000 subjects has read p95 109 µs, higher than D at 10,000 (92 µs). We did not investigate it.

**E5: what does cleanup do to foreground traffic?** read_current p95 during the burst divided by before it: A 1.31×, B 1.21×, C 0.86×, D 1.07×. So reads are hardly hurt. Writes are hurt more. Correct p95 over the measured phase with a 5% burst compared with no burst (E1): A 618 against 92 µs, B 832 against 147, C 397 against 95, D 924 against 152. A and B rise too, without forced compaction, so the cleanup job is not the only cause. The erasure work itself (synchronous state writes, tombstone batches) also competes. We did not separate these causes. Figure F6 shows the per-second p95 curves.

**E6: what do history and tombstones do to historical queries?** read_valid_at p95, measured phase before the burst compared with the burst window (from the first request on), from the catalogue:
- C: 1 version 25 → 35 µs, 4 versions 54 → 48, 16 versions 96 → 98.
- D: 1 version 44 → 61, 4 versions 89 → 95, 16 versions 195 → 202.
- read_known_at and read_bitemporal behave the same way.
- Versions per record dominate: about 4× from 1 to 16 versions. The effect of the burst is small and not always in the same direction. H4 (range tombstones raise historical-query latency) is only weakly supported.

---

## 7. Limitations, honestly

**What we cut or deferred (ADR-33).**
- Cut: every A and B erasure-burst cell except one A run and one B run at E2 5%. Background cleanup always ended at the 600 s timeout, so the other A/B runs would have cost about 10 hours and added no information. Those single A/B results are shown as "1 run, pending at the timeout" and never as a number. 26 status rows say "not run (cut, see ADR-33)". The E6 A/B cells at 1 and 16 versions are cut too.
- Deferred: E4 at 100,000 subjects is future work. The code and plan entries remain (`--tier 2c`), F8 shows 1,000 and 10,000 only, and the Results screen lists the cells as deferred.
- Skipped: the second ThreadSanitizer run at the end, because nothing under `src/engine` changed after the gate it passed.
- Space amplification as the spec defines it was not recorded. F5 shows on-disk bytes divided by logical bytes instead, and is labelled so (ADR-31 item 12).
- The page cache could not be dropped between runs (no root). Every manifest records `page_cache_dropped = false`.
- fl_bench used 3 worker threads instead of the spec's 4, because of the deliberate 3-CPU limit. Budget 4 in E3 therefore ran 4 cleanup threads on 3 CPUs.

**The overlap test (ADR-31 item 10, ADR-32 item 6).** To save time we wanted to run a new measurement while an A/B run sat idle waiting for its timeout. First we tested whether that changes results. The same A cell at 1,000 subjects ran alone twice, then once overlapped with another run's idle wait. The criterion was to stay within 3% of the alone runs' mean, or within their spread. The overlapped run was **10-23% faster**: p50 27 µs against 29/32, p95 57 against 61/66, p99 91 against 126/111. That fails the criterion, so overlap was rejected and every run ran alone. "Faster with a neighbour" is itself the lesson: the CPU's frequency and power state, not only the code, moves the numbers. The test also ran while a movie was playing, so we kept the conservative decision and retired the overlap code.

**Why absolute latencies depend on CPU state.**
- A laptop CPU changes its clock speed with temperature, turbo boost, power profile and load. A busier or warmer core can run faster or slower.
- We saw the package temperature jump from about 60 °C to about 96 °C in bursts, and other programs (browser, chat app, Claude Code itself) use CPU.
- So we fixed the conditions: turbo off, "balanced" profile, physical cooling, start below 60 °C, 90 s idle before each run, abort after 15 s above 85 °C, and discard any run where other programs averaged above 0.05 core. 54 runs were superseded under these rules (none deleted).
- Runs before 2026-11-21 did not record these conditions, so none of them are used.
- Take-away for the viva: trust the **ratios between configurations** measured under the same conditions (for example B/A 1.83). Do not claim the microseconds would be the same on another machine.

**Design limits (docs/overview.md).**
- Removal from managed files is not secure erasure of SSD cells, filesystem remnants, swap, backups or replicas.
- The MANIFEST, OPTIONS and LOG files are outside the claim (D21).
- Crypto-erasure only holds if no other copy of the key exists. A software key store gives no hardware guarantee.
- The token is a pseudonym, not anonymisation. Markers and timestamps may still be linkable.
- One record in retention postpones the whole subject (one key per subject).
- History is deliberately incomplete after erasure.
- Deadlines are goals, not guarantees.
- The hash chain proves integrity relative to the checkpoint, not against someone who controls both the log and the checkpoint.
- Synthetic workloads are not real systems.

**Defects we found and fixed (worth mentioning as process).**
- ADR-23: at 10,000 subjects, the first cleanup completed only 1 of 500 requests. Other subjects' range deletions in freshly flushed L0 files kept failing the conservative file check. We tested four hypotheses, then fixed it with escalated whole-file compaction (at most 4 rounds). The fix raised write amplification about 20% on the pilot. A regression test now needs 200/200 to complete.
- A snapshot-count race in the file check was also fixed.

---

## 8. Likely examiner questions with model answers

1. **What problem does ForgetLSM solve?** In an LSM store a delete only adds a tombstone, so data stays in files for an unknown time. We make erasure policy-aware (retention, holds), fast for access (milliseconds) and verifiable in the files (a file check with 0 hits), with an audit trail.

2. **Why RocksDB and not PostgreSQL?** We wanted to control the storage layer: key layout, compaction and the WAL. RocksDB is an embeddable LSM library with public APIs for DeleteRange, CompactRange and SstFileReader. PostgreSQL only stores our experiment results.

3. **What is bitemporal, in one sentence?** Each version has a valid-time interval (true in the world) and a transaction-time interval (known to the database), so you can ask "what did we believe at time k about time v".

4. **Why not just overwrite a corrected value?** Audits need to know what was believed earlier. A correction closes the old transaction interval and adds versions, atomically in one WriteBatch. T2 and the demo's three-version example show it.

5. **What happens to history when a subject is erased?** It is gone on purpose. Only a marker with four fields remains (token, request id, erased_at, versions_erased). That is a stated limit: history is incomplete after erasure.

6. **What is crypto-erasure, and is it your invention?** No. Encrypting data with a key and destroying the key to make the data unreadable is a known technique: Boneh and Lipton's revocable backups (1996), and it is standard in self-encrypting drives and cloud key management. We apply it per subject inside an LSM engine and combine it with physical cleanup.

7. **If you destroy the key, why also compact?** The ciphertext and the token are still in the files, and a leaked key copy would bring the data back. Configuration B shows this: access removed in 12.6 ms, but 0 of 500 clean in the files. Compaction removes the bytes. Encryption covers the time gap and copies outside our claim.

8. **Why one key per subject and not per record?** Erasure is whole-subject (spec D6). Retention is checked for the whole subject, so one key is enough, and it keeps the key store small. The cost is that one protected record postpones the whole subject.

9. **What exactly does "COMPLETED" guarantee?** The live SST and WAL files of the four column families contain no entry, tombstone or range-deletion endpoint in the subject's ranges, and no WAL bytes with the token or external ID. Test T11 confirms this with an independent fingerprint search over every file. It does not cover SSD cells, backups or the MANIFEST file.

10. **Why did A and B never finish?** Background compaction only runs when size thresholds are crossed. After the replay there was no traffic, so nothing compacted the subjects' files and the file check never reached 0 hits within 600 s. That supports H3.

11. **Is 12 seconds fast?** It is from authorization to clean files for 500 simultaneous requests, compared with never in A/B. For 10 requests it is 1.2 s. Access is blocked in about 5 ms. A law usually gives about a month to respond, so the risk is not seconds. The risk is files never being cleaned.

12. **What is write amplification, and why does it go up to 80?** Bytes physically written (WAL, flush and compaction) divided by the logical bytes the application wrote. Each forced compaction rewrites whole files to remove one subject. 500 of them raise WA from 15.5 to 80 (C). Coalescing brought it down to 47.8.

13. **What did the deadline experiment show?** The deadline is a scheduling goal, not a speed. With equal deadlines, EDF order is arrival order, so latency barely moved (11.8 s against 11.1 s). Only the miss count changed: 99% at 5 s, 0% at 30 s.

14. **Why didn't more compaction threads help?** Budget 4 gave 11.2 s against 11.8 s but WA 147 against 80. Our likely reason is that parallel forced compactions rewrite overlapping files and share 3 CPUs. We did not measure this cause separately, so I state it as a likely explanation.

15. **How do you know your measurements are trustworthy?**
    - The same trace (seed 42) is used for every configuration.
    - 3 runs per cell, reported as median with min-max.
    - A frozen binary (commit 08b406a) is recorded in each manifest.
    - Fixed thermal conditions, and runs with other programs above 0.05 core are discarded (54 superseded).
    - Numbers come only from engine output files, loaded into PostgreSQL.

16. **Why are A/B shown as "1 run, pending at the timeout"?** We ran one A and one B run at 5% with the full 600-second timeout. Neither cleaned any request, so no latency number exists. Showing 600 s would wrongly suggest a measured latency. Other A/B cells were cut (ADR-33) because they would always time out.

17. **What is the audit log's hash chain protecting against?** Silent edits, deletions or reordering of events. Changing any byte breaks the hash at that sequence number. The demo shows HASH_MISMATCH at seq 7. The checkpoint in a separate directory catches truncation. It does not protect against someone who can rewrite both the log and the checkpoint.

18. **What if the machine crashes in the middle of an erasure?** Every step writes its state synchronously before moving on, and every step is idempotent. Recovery runs before any operation is accepted and resumes at the next step. T8 kills the process at each of 14 failpoints, twice each, and the log still verifies.

19. **How do you prevent a read from seeing a half-erased subject?** Authorization and blocking happen in one exclusive-lock critical section on the subject. Reads take the shared lock and check the X marker first. Test T9 (eight writer threads during an erasure) and the concurrent read/write tests check this, and ThreadSanitizer (a race detector) ran with 0 warnings.

20. **What happens if the same student re-enrols with the same ID?** A new token and a new key are created, never linked to the erased data. The old token still answers ERASED (test T18).

21. **What is the file check's weakness?** RocksDB's public API does not expose range-tombstone endpoints, so the check is conservative: any range deletion in an overlapping file counts. That caused the ADR-23 livelock, which we fixed with escalated compaction. It also needs no open snapshots, so long-running readers can delay completion.

22. **Why is encryption so expensive in your results?** Two measured causes: creating and fsyncing a key file on each subject's first insert, and decrypting every stored version on each read before filtering by time. The second can be optimised (filter first, using the plaintext intervals). That is future work, because the core was frozen.

23. **What did the overlap test tell you?** Running beside an idle neighbour made a run 10-23% faster, so absolute latency depends on CPU state. We rejected overlap and ran every measurement alone, under fixed conditions.

24. **What is out of scope?** Distributed replication, production key management, legal rules per jurisdiction, backups and exported copies, SSD sanitisation, a custom compaction picker, and performance comparison with PostgreSQL.

25. **What would you do next?**
    - E4 at 100,000 subjects.
    - Decrypting only matching versions.
    - Precise range-tombstone endpoints in the file check.
    - A smarter coalescing or compaction policy to cut write amplification.
    - Real workloads.
    - Hardware-backed key storage.

26. **Can we write a research paper on it?** Plausibly a workshop or student-track paper, if it is framed carefully.
    - *Plausibly new:* (a) measuring, in one engine, the gap between access removal (milliseconds) and managed-file erasure (seconds, or never under background compaction), across four configurations that isolate encryption and scheduling; (b) combining bitemporal history, retention and hold postponement, crypto-erasure, deadline-scheduled forced compaction, a verifying file check and a hash-chained audit trail in one restart-safe sequence; (c) the negative and practical findings: deadlines do not speed cleanup, budget raises write amplification, coalescing halves both, and the conservative range-tombstone check can livelock.
    - *Read first:*
      - Sarkar et al., "Lethe: A Tunable Delete-Aware LSM Engine" (SIGMOD 2020). It bounds delete persistence latency in LSM trees and is the closest work, so you must compare with it.
      - Shastri et al., "Understanding and Benchmarking the Impact of GDPR on Database Systems" (VLDB 2020).
      - Kraska et al., "SchengenDB" (CIDR 2019).
      - Schwarzkopf et al., "Privacy and data deletion / GDPR compliance by construction" (2019).
      - Reardon, Basin and Capkun, "SoK: Secure Data Deletion" (IEEE S&P 2013).
      - Boneh and Lipton, "A Revocable Backup System" (1996).
      - Garg, Goldwasser and Vasudevan, "Formalizing Data Deletion in the Context of the Right to Be Forgotten" (Eurocrypt 2020).
      - Snodgrass and Jensen's work on bitemporal databases, and work on "vacuuming" temporal databases.
      - Schneier and Kelsey (1999) and Crosby and Wallach (2009) on tamper-evident logs.
      - Check these citations yourself before quoting them.
    - *Not new:* crypto-erasure, hash-chained logs, bitemporal models, EDF scheduling and forced compaction are each known.
    - *Weaknesses a reviewer will raise:* one laptop, synthetic workload, 3 runs, A/B shown by single runs, 100,000 subjects deferred, and no comparison against Lethe.

27. **Can we patent it?** Honestly, it is unlikely to be strong, and **this is not legal advice**: ask the RVCE IPR cell or a registered patent agent.
    - Its building blocks are known techniques (see Q26).
    - In India, Section 3(k) of the Patents Act excludes "computer programs per se", so software claims need a technical effect beyond the program.
    - Novelty can be lost by public disclosure before filing. That includes pushing the repository publicly, a report, a paper or this viva. Ask the IPR cell about timing before publishing if you want to keep the option open.
    - The most plausible angle is a specific technical method, for example escalated compaction triggered by a conservative file check. Even that would need a professional prior-art search.

28. **Why a simulated clock?** Retention and holds are calendar rules. A simulated clock lets tests and the demo jump to 30 June or 1 July deterministically, so the demo output can be checked byte for byte. Latency is always measured with the real steady clock.

29. **Why is the managed-file latency measured from authorization, not from the request?** Requests wait in a queue for the single erasure worker. At 10,000 subjects the arrival rate was 2.49 times the service rate, so request → authorized is queueing time. A queue model replayed from the measured times gave a 10,642 ms wait against 10,656 ms measured. The spec defines the metrics from t_authorized.

---

## 9. Five-minute demo script

Before you start, the bridge and the console are running (`docs/DEMO_CHECKLIST.md`). The browser is on `#/demo` in presenter mode, and the bottom bar shows "Engine connected", "Simulated day 2027-01-01" and "Demo step 0/10". Press → for each step. About 25 seconds per step; finish with Verify and Results.

| # | Press / click | Say this one sentence |
|---|---|---|
| 1 | → | "A student gets two records, a CGPA of 9.2 kept until 30 June and an advisory note kept until 31 March." |
| 2 | → | "On 10 March we correct the CGPA to 9.5 from 1 March, and nothing is overwritten: there are now three versions." |
| 3 | → | "Asking about 5 March as known on 6 March gives 9.2, and as known on 11 March gives 9.5: that is bitemporal history." |
| 4 | → | "On 15 March the student asks for erasure, and the engine postpones it, listing both retention blockers and the recheck day." |
| 5 | → | "In June a legal hold is placed, so even on 1 July, after retention ends, the request stays postponed with HOLD_ACTIVE." |
| 6 | → | "Releasing the hold authorizes the erasure and blocks access in the same instant; we pause here to show the blocked state." |
| 7 | → | "Every read now says ERASED, every write says SUBJECT_ERASING, and this survives a restart of the engine." |
| 8 | → | "We resume: the subject's key file is destroyed, and the external ID no longer resolves; only the token answers ERASED." |
| 9 | → | "The file check first finds 2 hits in the SST files; after the forced compaction it finds 0, and only then is the request COMPLETED." |
| 10 | → | "The audit log verifies with 12 events; we flip one byte and verify-log reports HASH_MISMATCH at sequence 7." |
| + | Audit chain screen → Verify | "The chain lights up link by link and breaks red exactly at the edited event." |
| + | Results screen → E2 tab | "In our experiments, background cleanup cleaned 0 of 500 subjects in 10 minutes; prioritized cleanup cleaned all 500 in about 12 seconds." |

If anything fails: press R R and repeat. If it still fails, run `make demo` in a terminal (same engine commands, checked against `tests/e2e/demo.expected`) or play `docs/recording/demo.webm`. Exit code 1 in steps 7, 8 and 10 is expected.

---

## 10. Glossary

| Term | Meaning |
|---|---|
| Access-removal latency | Time from authorization until nobody can read the data: key removed (B, D) or access blocked (A, C). |
| AES-256-GCM | Standard encryption with a 256-bit key that also detects tampering (authenticated encryption). |
| Associated data (AAD) | Data bound to a ciphertext without being encrypted. Here token‖record_id‖version_id. |
| Audit log | Append-only file of JSON events, one per erasure step, hash-chained. |
| Bitemporal | Each fact has valid time and transaction time. |
| Block latency | t_blocked − t_authorized. |
| Budget B | Maximum number of cleanup jobs running at once (default 1). |
| Censored | A request not clean by T_max. Its latency is unknown, not 600 s. |
| Checkpoint | Separate file with the last sequence number and hash, to detect truncation. |
| Coalescing | Merging nearby cleanup jobs into one compaction (span ≤ 128 MiB, deadlines within 5 s). |
| Column family | A separate key space inside one RocksDB database. |
| Compaction | RocksDB merging SST files into lower levels, dropping old versions and tombstones. |
| CompactRange / kForce | Manual compaction of a key range, forced to rewrite even the bottom level. |
| Configurations A-D | Encryption on/off × background/prioritized cleanup. |
| Correction | Changing a value for a valid-time range, which adds versions and never overwrites. |
| Crypto-erasure | Making data unreadable by destroying its encryption key. |
| Data subject | The person the data is about. |
| DeleteRange | One RocksDB tombstone covering a whole key range. |
| Deadline / DEADLINE_MISSED | Target time for cleanup (default 5 s). A miss is logged, not prevented. |
| EDF | Earliest-deadline-first scheduling. |
| External ID | The application's subject identifier (for example S000001). Stored only in the index and deleted at step 5. |
| File check | Scan of live SST and WAL files for the subject. Must find 0 hits before COMPLETED. |
| Flush | Writing the in-memory memtable to a new SST file. |
| fsync | Asking the OS to write data to disk now, so it survives a crash. |
| Half-open interval | [start, end): start included, end excluded. |
| Hash chain | Each entry's hash includes the previous hash, so one edit breaks all later links. |
| Hold | Legal freeze on a subject or record. Blocks erasure until released. |
| Idempotent | Safe to run twice with the same result. |
| LSM tree | Log-structured merge tree: append, flush to immutable files, merge later. |
| Managed files | Live SST and WAL files of the four column families (the scope of our claim). |
| Managed-file latency | t_clean − t_authorized: until the file check passes. |
| Memtable | In-memory sorted write buffer of RocksDB. |
| Nonce | A number used once per encryption (96 bits here). |
| p50 / p95 / p99 | The latency below which 50%, 95% and 99% of operations fall. |
| Postponed | Erasure waiting for retention to end or a hold to be released. |
| Recheck day | The day a postponed request is checked again automatically. |
| Retention | Legal duty to keep a record until retention_until. |
| Simulated clock | Test clock whose day is advanced by command, for deterministic runs. |
| Snapshot | A consistent read view in RocksDB. It keeps old data alive, so the file check waits for none to be open. |
| SST file | Immutable sorted file on disk in RocksDB. |
| Superseded run | A run kept in the manifest but not used (disturbed or under old conditions). |
| T_max | Timeout: 600 s after the last request. |
| Token | 128-bit random pseudonym for a subject. All keys start with it. |
| Tombstone | Marker meaning "deleted". The old data remains until compaction. |
| Transaction time | When the database recorded a version (µs, always increasing). |
| Valid time | When a fact was true in the world (days). |
| WAL | Write-ahead log: every write is appended here first for crash safety. |
| Write amplification (WA) | (WAL + flush + compaction bytes written) ÷ logical bytes written. |
| WriteBatch | A group of RocksDB writes applied atomically. |
