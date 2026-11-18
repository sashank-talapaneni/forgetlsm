# Design spec
This tab is the single source of truth for how ForgetLSM works. Changing anything in it needs both of you to agree. Section 1 settles every open choice; sections 2–11 specify the mechanisms.
## 1. Fixed decisions
| ID | Topic | Decision |
| D1 | Stack | C++17, CMake, RocksDB (version pinned in week 1, never changed), OpenSSL EVP for AES-GCM and SHA-256. Python 3 only for trace generation, analysis and the UI bridge (the UI itself is React with TypeScript); PostgreSQL only as the results catalogue (C13), never in the engine. Linux, or Windows with WSL2; all measured runs on one designated machine. |
| D2 | Valid time | Calendar day (UTC) as int32 days since 1970-01-01. Open end = INT32_MAX. |
| D3 | Transaction time | int64 microseconds since the Unix epoch from the injected clock. Strictly increasing: if the clock has not advanced, use previous + 1. One commit has one transaction time shared by every version it writes. Open end = INT64_MAX. |
| D4 | Intervals | Half-open [start, end): start included, end excluded. |
| D5 | Subject token | 128 random bits (OpenSSL RAND_bytes) created when an external subject ID is first inserted. The external ID to token mapping lives only in the subject index and is deleted at erasure. A later insert with the same external ID creates a new subject with a new token and key, never linked to the erased data. |
| D6 | Keys | One AES-256 key per subject. Erasure is whole-subject only. |
| D7 | Encryption | AES-256-GCM, fresh random 96-bit nonce per payload, 128-bit tag. Associated data = token ‖ record_id ‖ version_id (immutable fields only, because tx_end changes on correction). |
| D8 | What is encrypted | Payload only. Keys, intervals and policy fields stay plaintext so scans and compaction work. Consequence: the pseudonymous token appears in RocksDB keys until compaction removes them. |
| D9 | Key store | One 32-byte file per subject in a directory outside the RocksDB directory, named by token hex. Removal = overwrite with zeros, fsync, unlink, fsync the directory. The in-memory key cache is invalidated at block time and zeroed on eviction. No backup or other copy of any key exists. |
| D10 | Updates | Insert and correction only. There is no retraction; the only way to remove history is subject erasure. |
| D11 | Erased marker | One per subject, four fields only: token, request_id, erased_at (transaction time), versions_erased (count). No intervals, record ids or external ID. |
| D12 | Clock | A Clock interface. Real clock for the demo; simulated clock (days advanced explicitly) for tests and benchmarks. Both return microseconds since the epoch; the simulated clock returns midnight UTC of its current day; today = floor(microseconds / 86,400,000,000). Retention and holds use the Clock's day; latency always uses steady_clock. |
| D13 | Cleanup deadline | deadline = authorization time (real time) + D_cleanup, a per-run parameter. A scheduling goal, not a guarantee: a miss writes a DEADLINE_MISSED event with the lateness. |
| D14 | Cleanup mechanism | Flush all column families, then CompactRange with bottommost_level_compaction = kForce over each affected key range. No custom compaction picker. |
| D15 | Completion | A request is COMPLETED only when the file check in section 7 passes. |
| D16 | Audit log | Append-only JSON-lines file outside the RocksDB directory, fsync per event. hash = SHA-256(previous hash ‖ canonical event bytes); the genesis previous hash is 32 zero bytes. A checkpoint file (sequence, hash) in a different directory is rewritten after every append. |
| D17 | Interfaces | One binary `forgetlsm` with one-shot subcommands and a `serve` mode (JSON lines over stdin and stdout); a local React UI reaches serve through a thin FastAPI bridg`e`. Benchmarks use a separate in-process C++ driver `fl_bench` that replays a trace file. |
| D18 | Reference model | A brute-force in-memory C++ model inside the test suite; differential tests on seeded random operation sequences. |
| D19 | Configurations | Runtime flags in one binary: encryption on or off, cleanup mode background or prioritized. These give configurations A–D (Evaluation tab). |
| D20 | Storage settings | SST and WAL compression off in every configuration. All RocksDB options pinned (Evaluation tab, measurement protocol). |
| D21 | File-claim boundary | Managed files = live SST and WAL files of the four column families. MANIFEST, OPTIONS and info LOG files are outside the claim (MANIFEST stores boundary keys that may contain a token). |
| D22 | External ID | The external ID is stored only in the E key and the S value, and both are deleted at step 5. The cleanup job keeps it in memory, never on disk, so it can search for it. After a restart past step 5 it is gone: cleanup then compacts the whole E prefix range, the file check covers token-keyed data only, and CLEANUP_COMPLETED records external_id_checked = false. Measured benchmark runs never restart, so they always check it. |
## 2. Data model and keys
A record is one logical item (for example a student's CGPA) that has many versions over valid time and transaction time. One version is stored per RocksDB entry.
| Field | Type | Meaning |
| subject_token | 16 bytes | Pseudonymous subject id (D5) |
| record_id | uint64 | Equals the version_id of the record's first version |
| version_id | uint64 | (tx_start shifted left 8 bits) ‖ ordinal; the ordinal (0–254) numbers the versions written by one commit; a commit needing more is rejected with TOO_MANY_VERSIONS |
| valid_start, valid_end | int32 | Valid interval (D2, D4) |
| tx_start, tx_end | int64 | Transaction interval (D3, D4) |
| policy_class | uint8 | 0 = education, 1 = healthcare; used by workloads and reports only |
| enc | uint8 | 1 = payload encrypted, 0 = plaintext (configurations A and C) |
| nonce, ciphertext, tag | 12 bytes, payload length, 16 bytes | Encrypted payload; when enc = 0, nonce and tag are zero-filled and the payload is plaintext |
IDs: request_id and hold_id equal the transaction time of the commit that created them, which D3 makes unique. Integers inside keys are big-endian so byte order equals numeric order; integers inside values are little-endian.
| Column family | Key | Value |
| versions | token ‖ record_id ‖ version_id | enc, policy_class, valid_start, valid_end, tx_start, tx_end, nonce, ciphertext, tag |
| subject_index | 'E' ‖ external_id | token |
| subject_index | 'S' ‖ token | external_id, created_tx, record_count, version_count |
| subject_index | 'V' ‖ token ‖ record_id ‖ version_id | empty; one entry per version, so eligibility checks and erasure can list versions without reading ciphertext |
| policy_state | 'R' ‖ token ‖ record_id | retention_until (int32 day), policy_class |
| policy_state | 'H' ‖ token ‖ hold_id | scope (SUBJECT or RECORD), record_id (0 for SUBJECT), placed_at, released_at (INT64_MAX while active) |
| policy_state | 'Q' ‖ request_id | token, state, per-state timestamps, deadline, attempt, reason_code, recheck_day |
| policy_state | 'X' ‖ token | request_id, state; created when ACCESS_BLOCKED is reached, kept permanently, read before every query and write |
| audit_meta | 'M' ‖ token | Erased marker (D11) |
Every key is the token (after its one-letter prefix where shown), so each subject's entries form one contiguous key range per prefix in each column family: [prefix ‖ token, prefix ‖ token followed by 0xFF bytes). Erasure and cleanup use exactly these ranges.
## 3. Operations
These are all the operations the engine exposes, through the CLI, `serve` mode and `fl_bench`. External IDs are at most 64 bytes. Days are in the Clock's calendar (D12).
| Operation | Inputs | Effect | Result or error |
| insert_record | external_id, valid_from, payload, retention_until, policy_class | Creates the subject if new (token, key, E and S entries), then a new record with one version: valid [valid_from, open end), transaction [T, open end). One WriteBatch. | record_id; SUBJECT_ERASING if the subject is being erased |
| correct | external_id, record_id, valid_from, valid_to (default open end), payload | Section 4 algorithm | New version_ids; NOT_FOUND, INVALID_INTERVAL (valid_from not before valid_to), SUBJECT_ERASING, TOO_MANY_VERSIONS |
| read_current | external_id, record_id | Versions believed now (tx_end open) whose valid interval contains today | Version, NOT_FOUND or ERASED |
| read_valid_at | external_id, record_id, v | Believed now, valid interval contains day v | Version, NOT_FOUND or ERASED |
| read_known_at | external_id, record_id, k | Every version with tx_start ≤ k < tx_end: the whole valid-time timeline as the database knew it at k | List, NOT_FOUND or ERASED |
| read_bitemporal | external_id, record_id, v, k | Versions satisfying both the valid and the transaction condition | List, NOT_FOUND or ERASED |
| history | external_id, record_id | Every version of the record | List, NOT_FOUND or ERASED |
| set_retention | external_id, record_id, retention_until | Updates the R entry, logs RETENTION_CHANGED, rechecks postponed requests | OK, NOT_FOUND, SUBJECT_ERASING |
| place_hold | external_id, scope, record_id (RECORD scope only) | Creates an H entry, logs HOLD_PLACED | hold_id, NOT_FOUND, SUBJECT_ERASING |
| release_hold | hold_id | Sets released_at, logs HOLD_RELEASED, rechecks postponed requests | OK, NOT_FOUND |
| request_erasure | external_id | Starts the sequence in section 6; optional stop_after=block (stored in the Q entry) halts the sequence after ACCESS_BLOCKED until resume_erasure (demo only; benchmarks never set it) | request_id; NOT_FOUND; an open request for the same subject returns its existing request_id |
| cancel_erasure | request_id | Cancels a request that is POSTPONED | OK, NOT_CANCELLABLE |
| erasure_status | request_id | State, timestamp of each state reached, postponement reason, attempt count | Status record |
| status_by_token | token | Reads the X and M entries; the only way to ask about a subject after its external ID mapping is gone | ERASED with request_id and erased_at, ACTIVE, or NOT_FOUND |
| verify_log | none | Recomputes the hash chain and compares it with the checkpoint | OK, or first bad sequence number and reason |
| inspect_files | token | Runs the file check of section 7 without changing state | Report: files scanned, entries scanned, hits |
| advance_clock | days (simulated clock only) | Moves the Clock forward and rechecks postponed requests | New day |
Reads on a subject that has reached ACCESS_BLOCKED return ERASED. Writes on a subject with an authorized or later request return SUBJECT_ERASING. After the tombstone step the external ID no longer resolves, so reads by external ID return NOT_FOUND and only `status_by_token` still answers ERASED. A later insert with that external ID creates a new subject (D5).
## 4. Bitemporal algorithm
The application supplies valid time; the engine assigns transaction time. A correction to range [a, e) at commit time T runs these steps, all inside one WriteBatch:
- Take the subject's exclusive lock. If an erasure request for the subject is authorized or later, fail with SUBJECT_ERASING.
- Read the believed set B: every version of the record whose tx_end is the open end.
- For each version b in B that overlaps [a, e) (b.valid_start < e and b.valid_end > a): (a) rewrite b with tx_end = T; (b) if b.valid_start < a, write a left remainder with b's payload, valid [b.valid_start, a), transaction [T, open end); (c) if b.valid_end > e, write a right remainder with b's payload, valid [e, b.valid_end), transaction [T, open end).
- Write the new version: the new payload, valid [a, e), transaction [T, open end).
- Write a V entry for every new version and update the S counts.
Remainders are decrypted and re-encrypted with fresh version_ids and nonces, because the associated data contains the version_id (D7). If [a, e) overlaps nothing in B, only steps 4 and 5 run. Writing an identical payload still creates versions; there is no no-op detection.
Worked example, with all dates in one year. A grade 9.2 is inserted on Jan 1. On Mar 10 the application reports 9.5 effective Mar 1 (a = Mar 1, e = open end, T = Mar 10).
| Grade | Valid interval | Transaction interval | Written by |
| 9.2 | Jan 1 to open end | Jan 1 to Mar 10 | Insert, then closed in step 3a |
| 9.2 | Jan 1 to Mar 1 | Mar 10 to open end | Step 3b, left remainder |
| 9.5 | Mar 1 to open end | Mar 10 to open end | Step 4 |
A query for valid day Mar 5 as known on Mar 6 returns 9.2 (first row). The same valid day as known on Mar 11 returns 9.5 (third row). The reference model and test T2 must reproduce exactly this table.
A version x matches a bitemporal query (v, k) when:
A valid-time query uses k = now (tx_end is the open end). A transaction-time query drops the condition on v and returns every matching version.
Invariants, checked after every operation in test T3:
- I1. For one record and any k, the versions whose transaction interval contains k have pairwise disjoint valid intervals.
- I2. A closed transaction interval (tx_end not the open end) is never modified again.
- I3. tx_start < tx_end for every version.
- I4. The S entry's version_count equals the number of V entries for the subject.
## 5. Retention and eligibility
A subject is eligible for erasure only when every one of its records is out of retention and nothing holds it. The decision is always about the whole subject, which is why one key per subject is enough (D6).
- Retention. Each record has a retention_until day (R entry). Retention is active while today < retention_until and expired when today ≥ retention_until.
- Holds. A hold has scope SUBJECT or RECORD and is active until released. Any active hold on the subject, of either scope, blocks erasure.
- Eligibility. The subject is ELIGIBLE when every record's retention has expired and no hold is active. Otherwise the request is POSTPONED.
- Postponement reason. The reason lists every blocker: RETENTION_ACTIVE with record_id and retention_until, or HOLD_ACTIVE with hold_id and scope. recheck_day is the latest retention_until among active-retention records; if any hold is active, the request is rechecked when a hold is released instead.
- Recheck triggers. release_hold, set_retention, insert_record on the subject (a new record can add a blocker), and the Clock reaching the smallest recheck_day. The engine tests that day on every operation and once per second in `serve` and `fl_bench`.
- Automatic authorization. A postponed request that becomes eligible is authorized without resubmission.
- Freeze. From authorization onward, set_retention and place_hold fail with SUBJECT_ERASING, so eligibility cannot change under a running erasure.
- Atomic authorization. Authorization and access blocking (section 6, steps 2 and 3) happen in one exclusive-lock critical section, so no operation can observe an authorized but unblocked subject.
Example. A subject has record A (retention_until Jun 30) and record B (retention_until Dec 31). A request on Jul 1 is POSTPONED with reason RETENTION_ACTIVE for B and recheck_day Dec 31. If a hold is placed on A on Aug 1, the request is still POSTPONED on Dec 31 with reason HOLD_ACTIVE; releasing the hold authorizes it at once.
## 6. Erasure sequence
The request moves through the states REQUESTED, POSTPONED or AUTHORIZED, ACCESS_BLOCKED, KEY_REMOVED, CLEANUP_PENDING and COMPLETED. Losing access (steps 3 and 4) and losing bytes from files (steps 6 and 7) are tracked as separate milestones with separate timestamps.
| Step | State entered | Actions | Durable write and event | If the process dies here |
| 1 | REQUESTED | Persist the Q entry | Synchronous write; ERASURE_REQUESTED | Recovery runs step 2 |
| 2 | POSTPONED or AUTHORIZED | Under the subject's exclusive lock, evaluate eligibility (section 5). If not eligible, store reason and recheck_day. If eligible, set authorized_at and deadline = authorized_at + D_cleanup | Synchronous write; ERASURE_POSTPONED or ERASURE_AUTHORIZED | Recovery repeats step 2 |
| 3 | ACCESS_BLOCKED | Same lock hold: one synchronous WriteBatch writes the X entry and the new Q state and clears the postponement reason; then drop the subject from the key cache and every plaintext cache; release the lock | ACCESS_BLOCKED | Recovery repeats step 3 before any operation is accepted |
| 4 | KEY_REMOVED | Remove the key as in D9. In configurations A and C there is no key: record the state as skipped | Synchronous write; KEY_REMOVED or KEY_REMOVAL_SKIPPED | Recovery repeats; a missing key file counts as success |
| 5 | CLEANUP_PENDING | One synchronous WriteBatch: DeleteRange over the subject's ranges in versions, the V entries, R entries and H entries; delete the E and S entries (external_id is read from S first); write the M marker; set the Q state and the deadline | TOMBSTONED, CLEANUP_QUEUED | The batch is atomic: either it is fully applied or recovery repeats it |
| 6 | CLEANUP_PENDING | Configurations C and D: the scheduler runs the job (section 7). Configurations A and B: no job; the engine polls the file check once per second | CLEANUP_STARTED | Recovery requeues the job |
| 7 | COMPLETED | Run the file check. On pass: set COMPLETED. On failure: log CLEANUP_CHECK_FAILED, add 1 to attempt and retry after 1 second; after 10 failed attempts set the NEEDS_ATTENTION flag, visible in erasure_status | Synchronous write; CLEANUP_COMPLETED | Recovery requeues the job |
Any I/O error in a step records last_error and retries the same step after 1 second; the state does not advance. The Q entry, the X entry and the M marker are kept permanently; the Q reason is cleared in step 3.
Who runs which step. request_erasure runs step 1 and returns the request_id. One erasure worker thread then runs steps 2–5 for queued requests in request order. Steps 6 and 7 run on the cleanup scheduler (C, D) or the poller (A, B). The time from request to authorization therefore includes queue wait, which is why latency metrics start at t_authorized.
Recovery runs on open, before the engine accepts any operation. It reads every Q entry and resumes at the next unfinished step: REQUESTED to step 2, AUTHORIZED to step 3, ACCESS_BLOCKED to step 4, KEY_REMOVED to step 5, CLEANUP_PENDING back into the queue, POSTPONED back into the recheck timer. Every step is idempotent. The code has a named failpoint after each step so test T8 can kill the process at every boundary.
## 7. Cleanup scheduler and file check
Cleanup ranges. One job covers one subject: versions [token, token+0xFF…); subject_index the V range, the S key and the E key (the whole E prefix range if the external ID is no longer known after a restart); policy_state the R range and the H range. The X, Q and M entries are kept by design and are excluded from cleanup and from the file check.
Scheduler (configurations C and D).
- The queue is ordered by earliest deadline first; ties go to the older authorized_at.
- At most B jobs run at once (B = compaction budget, default 1). A job flushes all column families (wait for completion), then calls CompactRange with bottommost_level_compaction = kForce on each range of the job, then runs the file check.
- Coalescing is a flag, off by default. When on: if at least two queued jobs have deadlines within the next 5 seconds, they are replaced by one CompactRange over [smallest start key, largest end key] of their ranges, provided GetApproximateSizes of that span is at most 128 MiB; otherwise they run separately in deadline order.
- No RocksDB rate limiter is used in any configuration. The budget B is the only throttle.
- If the file check passes after the deadline, a DEADLINE_MISSED event with the lateness (pass time minus deadline) is logged before CLEANUP_COMPLETED.
Background cleanup (configurations A and B). No manual flush or compaction. RocksDB's own compaction runs under the foreground workload, and the engine only polls the file check once per second until it passes or the experiment's timeout T_max is reached (a run that hits T_max is recorded as censored). The file check itself never flushes or compacts, so it cannot speed cleanup up.
File check. Read-only and run in-process.
- Preconditions: the engine holds no open snapshot or iterator, and no checkpoint directory exists. Otherwise fail with SNAPSHOT_OPEN or CHECKPOINT_PRESENT.
- SST scan: for every live SST file whose key range overlaps a cleanup range, open it with SstFileReader and iterate every entry in that range. A point entry of any type (including a deletion) or a range-deletion endpoint inside a cleanup range counts as a hit. Any hit fails the check with SST_HITS and the file number. Because tombstones count, a pass means bottom-level compaction has dropped them.
- WAL scan: list the live WAL files (GetSortedWalFiles) and search each file's bytes for the 16-byte token and, if the job still knows it, the external ID (D22). Any hit fails the check with WAL_HITS.
- Pass: record files scanned, entries scanned, hits (0), duration and external_id_checked (D22) in the CLEANUP_COMPLETED event.
Independent verification (tests only). Before erasure, capture a fingerprint of the subject's data: the first 32 bytes of one ciphertext in encrypted configurations, or a 32-byte canary string embedded in every payload in plaintext configurations. After COMPLETED, search every file in the database directory for it. Test T11 requires zero hits, which shows the production check is not fooled. The claim covers managed files only (D21). inspect_files is meaningful only before COMPLETED: afterwards the Q, X and M entries legitimately contain the token, so WAL hits can be non-zero.
## 8. Audit log
The log records what the erasure procedure did, in order, so a reviewer can detect later edits. It never contains payloads, external IDs or record_ids; the only identifier is the token.
| Event | Written at | Details |
| ERASURE_REQUESTED | Step 1 | none |
| ERASURE_POSTPONED | Step 2 | Count of blockers per type, recheck_day |
| ERASURE_AUTHORIZED | Step 2 | deadline |
| ACCESS_BLOCKED | Step 3 | none |
| KEY_REMOVED, KEY_REMOVAL_SKIPPED | Step 4 | none |
| TOMBSTONED | Step 5 | versions_erased |
| CLEANUP_QUEUED | Step 5 | deadline |
| CLEANUP_STARTED | Step 6 | attempt |
| CLEANUP_CHECK_FAILED | Step 7 | reason code, attempt |
| DEADLINE_MISSED | Step 7 | lateness in microseconds |
| CLEANUP_COMPLETED | Step 7 | files scanned, entries scanned, hits, duration, external_id_checked |
| HOLD_PLACED, HOLD_RELEASED | Those operations | scope |
| RETENTION_CHANGED | set_retention | new retention_until day |
Every event has: seq (uint64 from 1), real_time (microseconds), event_type, request_id (0 if none), token, details (a JSON object), prev_hash and hash.
Hash. canonical bytes = seq (8 bytes) ‖ real_time (8) ‖ event_type code (1) ‖ request_id (8) ‖ token (16) ‖ length of details (4) ‖ details as UTF-8 JSON with sorted keys and no whitespace; integers little-endian. hash = SHA-256(prev_hash ‖ canonical bytes). The first event's prev_hash is 32 zero bytes (D16).
Checkpoint. After each append the pair (seq, hash) is written to the checkpoint file by writing a temporary file, fsync, then rename.
Verification. Recompute the chain from the first event and compare with the stored values and with the checkpoint. Failure reasons: HASH_MISMATCH (an event was edited), CHAIN_BREAK (an event was deleted or reordered), SEQ_GAP, CHECKPOINT_MISMATCH (the tail was truncated or replaced), MALFORMED. The report names the first bad seq.
Crash rule. An event is appended after its durable write. On recovery, for every request, any event implied by a state already reached but missing from the log is appended with details recovered = true, so an event is never missing, though it may carry that flag.
What it proves. A change to the log is detected relative to the checkpoint. A person who can rewrite both the log and the checkpoint is outside the trust boundary. The log records actions taken; the physical evidence is the file check result inside CLEANUP_COMPLETED, and neither is proof of destruction beyond managed files.
## 9. Concurrency
- Subject locks. A std::shared_mutex per stripe, 1,024 stripes selected by hashing the token (a collision only causes waiting). Reads take it shared. insert, correct, set_retention, place_hold, release_hold and erasure steps 2 and 3 take it exclusive.
- Read rule. A read checks the X entry once, under the shared lock, before it touches a key or decrypts. Because erasure step 3 needs the exclusive lock, no read can be in progress when a subject becomes blocked.
- Commit mutex. One global mutex covers assigning T and committing the WriteBatch, so transaction times are strictly increasing in commit order (D3).
- Threads. RocksDB background threads do flushes and compactions without subject locks. One erasure worker thread runs steps 2–5 (section 6). The cleanup scheduler has B worker threads; one thread runs the recheck timer. Audit appends are serialized by one mutex, so seq order is append order.
- Invariant. No version for a token is committed after its X entry exists (test T9).
## 10. Interfaces
Command line: `forgetlsm --db DIR --keys DIR --log DIR [--clock real|sim] [--encrypt on|off] [--cleanup background|prioritized] [--json] COMMAND`. The log directory holds two subdirectories, `log/` and `checkpoint/`.
| Command | Operation (section 3) |
| insert, correct | insert_record, correct |
| read --mode current, valid, known, bitemporal, history | The matching read operation |
| retention set, hold place, hold release | set_retention, place_hold, release_hold |
| erase request [--stop-after block], erase resume, erase status, erase cancel | request_erasure, erasure_status, cancel_erasure |
| token-status, verify-log, inspect-files, clock advance | status_by_token, verify_log, inspect_files, advance_clock |
| serve | Reads one JSON object per line on stdin (`{"op": ..., args}`), writes one JSON line per response, same operations |
Benchmark driver: `fl_bench --trace FILE --config A|B|C|D --out DIR`. A trace is JSON lines, one operation per line with fields seq, phase (load, warmup or measure), thread, op and args. Each thread replays its own operations in order, closed loop. The driver writes a per-operation latency CSV, an erasure timeline CSV (one row per request with timestamps for request, authorization, block, key removal, tombstone and completion), an engine statistics JSON and an environment manifest.
UI (React and Vite, reaching serve through a FastAPI bridg`e`): (1) Record timeline, valid time on the x axis and transaction time on the y axis, one rectangle per version, with date pickers for v and k that highlight the matching version; (2) Erasure panel, a request form, progress through the seven steps with timestamps, the postponement reason, file-check hit counts before and after, and a verify-log button; (3) Results, plots read from the benchmark CSVs. A presenter mode runs the ten demo steps with one click each and shows the matching CLI command; the CLI stays the real interface and the fallback.
## 11. Synthetic data
No real personal data is used anywhere. External IDs look like S000001. Education subjects (policy_class 0) hold records such as a CGPA entry; healthcare subjects (policy_class 1) hold records such as a diagnosis code with a note. A payload is a small JSON object padded with random filler to payload_size bytes (default 256). Test subjects carry a 32-byte canary string at the start of every payload (section 7). Every random choice comes from a seeded PRNG and the seed is written to the run's environment manifest.