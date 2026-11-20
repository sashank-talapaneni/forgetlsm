# Decisions log
## ADR-1 Pausing an erasure for the demo (2026-11-06, delegated by the team)
Problem: demo step 7 queries after ACCESS_BLOCKED but before the tombstone; step 8 shows the key file present then gone. Erasure steps normally run straight through.
Decision: add `erase request --stop-after block` (operation request_erasure gains optional stop_after) and `erase resume REQUEST_ID` (resume_erasure). stop_after is stored in the Q entry, so it survives restarts. Default none; benchmarks never set it. Evaluation demo step 7 reads: "ERASED for every query (before the tombstone); correction returns SUBJECT_ERASING; unchanged after restart". After the tombstone (steps 8-9) reads by external ID return NOT_FOUND and token-status returns ERASED. Add T21 for this option (pause survives restart; resume completes).
The plan doc (Design spec section 3 and 10, Evaluation T21 and demo steps 7-8) has been amended to match.

## ADR-2 Key-encoding details left open by spec section 2 (2026-11-18, answered by the team in the P0 session)
Problem: spec §2 fixes the key layouts but not three byte-level details.
Decisions:
1. Range end. A range for a prefix is [prefix, prefix followed by N bytes 0xFF) with N = (bytes that follow the prefix in that key type) + 1: 17 for versions and V (record_id + version_id), 9 for R, H and per-record ranges, 1 for S, X and M, 65 for the whole E range, 9 for the whole Q range. The end sorts after every possible key of that type, even an all-0xFF one.
2. Key integers. record_id, version_id, hold_id and request_id are stored big-endian and must be in [0, INT64_MAX]. Encoders reject other values with an error (no key is written); decoders reject keys whose integer has the top bit set. Transaction times are never negative (D3), so nothing valid is excluded.
3. External ID. 1 to 64 bytes, raw bytes after 'E' with no terminator or length; empty is rejected.
Note: no key contains valid time, so no valid-time key encoding exists (valid times live only in values, little-endian, spec §2).

## ADR-3 Trace argument encoding (2026-11-18, answered by the team in the P0 session)
Problem: spec §10 fixes the trace line fields (seq, phase, thread, op, args) but not how args are written, and a trace is generated before the engine assigns any id.
Decisions:
1. Days (valid_from, valid_to, retention_until, v) are ISO dates "YYYY-MM-DD" (UTC); the replayer converts them to int32 days (D2). An open valid_to is null or omitted. Transaction time k stays an int64 microsecond integer (D3).
2. Engine-assigned ids are referenced by the seq of the trace line that created them: record_ref (insert_record), hold_ref (place_hold), request_ref (request_erasure), subject_ref (the insert_record that created the subject, used where an operation takes a token). The replayer keeps a seq-to-id map. A ref must point to an earlier line in the same thread or in an earlier phase, so replay order is deterministic (T15).
3. Payloads: args.payload is a small JSON object, args.payload_size the padded length (default 256), args.canary = true marks test subjects. The replayer pads with filler from a PRNG seeded by (trace seed, seq), so replays are byte-identical. The first line of a trace is a header {"trace_header": {"version": 1, "seed": N}}.
Full format: docs/trace-schema.md.

## ADR-4 Meaning of the OpenSSL pin (2026-11-18, answered by the team after P0)
Problem: third_party/VERSIONS records OPENSSL_PACKAGE=libssl-dev=3.0.13-0ubuntu3.15, but an Ubuntu security update installed 3.0.13-0ubuntu3.16 on the designated machine. Rule 7 says pins never change.
Decisions:
1. The OpenSSL pin is the library version 3.0.13 (OPENSSL_VERSION), which CMake enforces. VERSIONS is not edited.
2. OPENSSL_PACKAGE is the package revision installed on P0 day, kept only as a record. Ubuntu security revisions of 3.0.13 (3.0.13-0ubuntuX.Y) are allowed.
3. Every run records the exact installed libssl-dev/libssl3 revision in its environment manifest (spec §11).
4. Before the measured runs in P9, run `sudo apt-mark hold libssl-dev libssl3` so the revision cannot change during the experiments. Release the hold after P10.

## ADR-5 Reference-model details left open by spec sections 3 and 4 (2026-11-18, answered by the team in the P1a session)
Problem: spec §3 and §4 fix the correction algorithm and the read modes, but not the version numbering inside one commit, empty results, list order, or two edge cases.
Decisions:
1. Ordinals. Versions get ordinals in the order spec §4 writes them: walk the believed set B by valid_start ascending; for each overlapping version b, first its left remainder, then its right remainder; the new version comes last. A closed version keeps its version_id (only tx_end changes). Insert writes one version with ordinal 0, so record_id = version_id = tx_start << 8. In the worked example the 9.2 left remainder is ordinal 0 and 9.5 is ordinal 1.
2. Reads with no match. read_current and read_valid_at return NOT_FOUND when the record exists but no believed version contains the day. read_known_at, read_bitemporal and history return an empty list when nothing matches; NOT_FOUND only for an unknown subject, an unknown record, or a record of another subject. Every list is sorted by version_id ascending (RocksDB key order).
3. TOO_MANY_VERSIONS. Believed versions are disjoint (I1), so one correction writes at most 3 versions (2 remainders + the new one), and the 255 limit cannot be reached through insert or correct. The check stays in the code. The reference model takes a test-only option max_versions_per_commit (default 255, range 1-255) so a test can reach the check with a lower limit; a second test confirms 3 is the real maximum.
4. Empty insert interval. insert_record with valid_from = INT32_MAX returns INVALID_INTERVAL, writes nothing and creates no subject.
5. Failed operations. An operation rejected with NOT_FOUND, INVALID_INTERVAL, TOO_MANY_VERSIONS or an invalid external ID draws no transaction time and changes nothing (the version count is known before T is drawn).

## ADR-6 Value bytes, two RocksDB options, T1 query set (2026-11-18, answered by the team in the P1b session)
Problem: spec §2 lists the value fields but not how variable-length fields are delimited or how wide the counts are; the Evaluation measurement protocol does not say whether the block cache is shared, and RocksDB v10.6.2 changed a level-sizing default; T1's "every v and k" read as a cross product is too slow to run.
Decisions:
1. Values hold the fields in spec §2 order, integers little-endian, with no length bytes. Variable-length parts get their length from the value size.
   - versions: enc u8, policy_class u8, valid_start i32, valid_end i32, tx_start i64, tx_end i64, nonce 12 bytes, ciphertext (size - 54 bytes), tag 16 bytes.
   - S: external_id (size - 24 bytes, must be 1-64), created_tx i64, record_count u64, version_count u64.
   - R: retention_until i32, policy_class u8 (5 bytes). V: empty.
   Decoders reject wrong sizes, enc other than 0 or 1, and (for S) an external_id outside 1-64 bytes.
2. Block cache: one LRU cache of 64 MiB shared by all four column families.
3. level_compaction_dynamic_level_bytes = false (pinned with the other options), so L1 = 16 MiB and L2 = 160 MiB and the default dataset spans L0-L2 as the protocol expects.
4. T1 query set, every 100 operations and for every record: history; read_current; read_valid_at at every distinct v in {start - 1, start, end - 1, end} of the record's valid intervals; read_known_at at every distinct k in the same set of its transaction intervals; read_bitemporal at each version's own 4 v points x 4 k points. Seeds run in parallel threads, each with its own database directory.

## ADR-7 T1 full profile reduced to seeds 1-60 (2026-11-18, team decision)
Problem: docs/evaluation.md T1 defines the differential test as seeds 1-100 x 10,000 operations. On the development laptop one 3-seed batch takes about 6 minutes on 3 threads (the session's deliberate 3-CPU quota), and an earlier unthrottled run overheated the laptop and shut it down.
Decision: T1 full profile reduced from seeds 1-100 to 1-60 by team decision; reason: laptop thermal constraints and 42+ seeds already passed with 0 failures; the fast profile still runs on every make test.
This is a deviation from the Evaluation tab T1 definition (seeds 1-100); the team updates docs/evaluation.md itself. `make t1-full`, `scripts/t1_batches.sh` and the FullT1Profile test now default to and accept seeds 1-60 only. The fast profile (seeds 1-10 x 2,000 ops) is unchanged.

## ADR-8 Locking details left open by spec section 9 (2026-11-19, answered by the team in the P2a session)
Problem: Prompt 4 asked for lock-free reads, but spec section 9 says reads take the subject stripe shared (the read rule that erasure step 3 relies on). Spec section 9 also picks the stripe by hashing the token, which a first insert of a new external ID does not have yet, so two concurrent first inserts could each create a subject.
Decisions:
1. Reads follow spec section 9: take the subject stripe shared, then take the RocksDB snapshot and read under it. Readers never block each other; they wait only while a writer holds the same stripe.
2. A second set of 1,024 std::mutex stripes, chosen by hashing the external ID. insert_record takes its stripe exclusive around "resolve or create the subject", so concurrent first inserts of one external ID create exactly one subject (one E and one S entry). Only insert takes it.
3. Lock order: external-ID stripe -> subject stripe -> commit mutex. All locks are taken through LockManager guards (src/engine/lock_manager.h), which check the order at run time and abort on a violation.
4. The commit mutex covers drawing T, building the WriteBatch (version ids contain T, payloads are sealed with them) and DB::Write. Validation and reads of the current state happen before it, under the subject lock.
5. correct and the reads find the token, lock its stripe, then resolve the external ID again; if the mapping changed (possible once erasure deletes E entries) they retry, at most 8 times.
6. Failpoints (src/engine/failpoint.h) are compiled in when the CMake option FL_FAILPOINTS is ON: default ON, OFF for CMAKE_BUILD_TYPE=Release. Measured benchmark runs (P9) use a build with FL_FAILPOINTS=OFF. Six points: insert/correct x before_build, after_build, after_write. An error at after_build uses up its T (a gap, allowed by D3).
7. Test thread counts follow FL_JOBS, default 3 (Makefile, ci.sh and test helpers). The concurrency tests use max(2, FL_JOBS) threads, because one thread cannot test concurrency.

## ADR-9 Restart floor, T15 determinism, JSON, payload filler (2026-11-19, answered by the team in the P2b session)
Problem: D3 requires strictly increasing transaction times but the spec does not say how the engine learns the last one after a restart. T15 asks for identical read outputs, but a multi-threaded closed-loop replay interleaves differently on every run (and T = previous + 1 follows the global commit order). The replayer must parse JSON and the repo has none. docs/trace-schema.md leaves the payload filler and canary to P6b, but the replayer needs them now.
Decisions:
1. Transaction-time floor: Store::Open scans every stored transaction time (versions tx_start and finite tx_end, S created_tx; later phases add H hold_id, Q request_id and timestamps, M erased_at, and any other T they store) and raises the TxTimeSource above the maximum, so the next T is greater than everything stored even if the clock reads lower. No new key type (spec section 2 unchanged). A test checks that after a session the recovered floor equals the session's last committed T; every later phase extends that test with its new commit types.
2. T15: the replayer has a deterministic mode that replays every line in seq order on one thread; T15 replays one trace twice in that mode and compares every operation's output and the final state byte for byte (ids and transaction times included). The multi-threaded mode (fl_bench) is the same code but is not claimed to be deterministic. Request states join T15 when erasure exists (P3-P5).
3. JSON: a small strict parser of our own (src/engine/json.{h,cpp}), no new dependency.
4. Payload bytes = [canary, if canary is true] + the payload object as compact canonical JSON (object keys sorted, no spaces) + filler up to payload_size. Filler = lowercase hex characters from std::mt19937_64 seeded with (header seed) XOR (seq * 0x9E3779B97F4A7C15), one PRNG draw per character, character = "0123456789abcdef"[draw & 0xF]. Canary = "FLCANARY" + 24 such characters drawn from the same PRNG first (32 bytes). Implemented in src/bench/replayer.cpp (BuildPayload). If the canary and JSON are already longer than payload_size they are kept whole, with no filler. The P6b generator uses the same rule.

## ADR-10 Retention, holds, eligibility details (2026-11-19, answered by the team in the P3a session)
Problem: T5 and T6 start with request_erasure, which is Prompt 7 (P3b). Spec section 2 lists the H and X value fields but not their bytes. set_retention is a commit but the R value has no field for its transaction time. Several hold edge cases are open.
Decisions:
1. Split of T5/T6. Prompt 6: Store::EvaluateEligibility(external_id) reads the R and H entries under the subject's exclusive lock and returns ELIGIBLE or POSTPONED with every reason and recheck_day (spec section 5), writing nothing. T6 (two records, one in retention: whole subject POSTPONED, every column family byte-identical before and after) and the eligibility part of T5 (retention_until - 1 vs retention_until, hold only, release hold, reads still succeed) run on it. Prompt 7: request_erasure, the Q entry with the stored reason, automatic authorization, recheck, T16, and T5/T6 through request_erasure. The key-file part of T5 waits for P4.
2. Value bytes, ADR-6 style (little-endian, no length bytes). H = scope u8 (0 SUBJECT, 1 RECORD), record_id u64 (0 for SUBJECT), placed_at i64, released_at i64 (INT64_MAX while active): 25 bytes. X = request_id u64, state u8: 9 bytes. Request state codes: 1 REQUESTED, 2 POSTPONED, 3 AUTHORIZED, 4 ACCESS_BLOCKED, 5 KEY_REMOVED, 6 CLEANUP_PENDING, 7 COMPLETED. Decoders reject wrong sizes and unknown codes.
3. set_retention draws a transaction time (one commit = one T, D3) but stores it nowhere in RocksDB. The restart floor guarantee is "above every stored T" (ADR-9 item 1); a reused set_retention T is unobservable. When the audit log arrives (P5), RETENTION_CHANGED carries the T and the floor also covers the log's last T.
4. Holds: hold_id = T of the place_hold commit; released_at = T of the release_hold commit. place_hold with scope RECORD and an unknown record returns NOT_FOUND. release_hold of an unknown or already-released hold returns NOT_FOUND and writes nothing. release_hold on a blocked subject returns OK (spec section 3 lists only OK and NOT_FOUND for it; the Freeze covers set_retention and place_hold). release_hold finds the subject by scanning the H keys for the hold_id. set_retention on an unknown record returns NOT_FOUND.

## ADR-11 Erasure request details left open by spec sections 2, 3, 5, 6 (2026-11-19, answered by the team in the P3b session)
Problem: spec section 2 lists the Q fields but not their bytes, and one reason_code cannot hold the blocker list that section 5 asks for; ADR-1 needs stop_after stored. cancel_erasure has no state to move to (ADR-10 codes 1-7). resume_erasure is not in the section 3 table. The recheck timer's driver and its startup behaviour are not fixed.
Decisions:
1. Q value bytes, ADR-6 style (little-endian, no length bytes): token 16 | state u8 | flags u8 (bit0 stop_after_block, bit1 needs_attention) | requested_at, postponed_at, authorized_at, blocked_at, key_removed_at, tombstoned_at, completed_at, cancelled_at, updated_at (i64 each) | deadline i64 | attempt u32 | reason_code u8 (bit0 RETENTION_ACTIVE, bit1 HOLD_ACTIVE) | recheck_day i32 | last_error u8 (0 none, 1 IO_ERROR) = 108 bytes, then one 22-byte entry per blocker: kind u8 (0 RETENTION_ACTIVE, 1 HOLD_ACTIVE), record_id u64, retention_until i32, hold_id i64, scope u8. Size must be 108 + 22N. Per-state timestamps are the transaction time T of the commit that first entered that state (INT64_MIN = not reached); updated_at is the T of the latest Q write, so every Q commit's T is stored and the restart floor covers it. deadline is real time in microseconds (D13) = real time at authorization + D_cleanup, from a real-time source injectable through StoreOptions so tests are deterministic; it is not a transaction time. recheck_day = INT32_MAX means none. Step 3 clears reason_code, recheck_day and the blocker list.
2. cancel_erasure: new terminal state code 8 CANCELLED (Q only; an X entry never carries it), cancelled_at = T. Only POSTPONED can be cancelled; REQUESTED, AUTHORIZED or later, and CANCELLED return NOT_CANCELLABLE; an unknown request_id returns NOT_FOUND. A cancelled request is not open, so a new request_erasure for that subject creates a new request. Q entries are kept permanently.
3. resume_erasure(request_id): unknown -> NOT_FOUND. stop_after set (any state) -> one synchronous Q write clears it and the request is queued for its next step -> OK. stop_after not set -> OK, nothing written (idempotent). Until Prompt 8 the step after ACCESS_BLOCKED (step 4) does not exist, so the T21 part "reaches COMPLETED" waits for P4-P6.
4. Recheck timer: one thread waiting on a condition variable, woken by every store operation (cheap check: today >= smallest recheck_day), by Store::advance_clock, and by release_hold, set_retention and insert_record on a subject with a POSTPONED request. It queues due requests to the erasure worker, which repeats step 2. A real-time poll once per second is a StoreOption, off by default (serve and fl_bench turn it on with --clock real). On open, recovery queues every POSTPONED request for one immediate recheck, so a day passed while the process was down is caught.

## ADR-12 Key Manager and AES-GCM details left open by D7 and D9 (2026-11-19, chosen in the P4a session under the standing rule "pick the recommended option")
Problem: D7 fixes the associated data fields but not their byte order; D9 fixes the key store and removal but not when a key is created, file modes, the cache bound, or how encryption is selected.
Decisions:
1. Associated data = token (16) || record_id (8, big-endian) || version_id (8, big-endian), the same bytes as the versions key. Nonce 12 random bytes (RAND_bytes) per Seal, tag 16 bytes, enc = 1.
2. Key creation: at the insert that creates the subject, after the token is drawn and before the WriteBatch (a key is durable before any data sealed with it). Write "<hex>.tmp" (mode 0600), fsync, rename to "<hex>", fsync the directory (created with mode 0700). If the insert then fails, the key file is an orphan that no data refers to; it is left in place.
3. Cache: in-memory LRU of at most 4,096 keys; evicted or dropped keys are zeroed with OPENSSL_cleanse. Step 3 drops the subject's key from the cache.
4. Errors: a missing key file reads as NOT_FOUND "no key for subject"; a failed tag check (modified ciphertext, tag, nonce or associated data) as ERROR "payload authentication failed"; enc = 0 under encryption and enc = 1 without it are errors.
5. Selection: StoreOptions.encrypt (default off) and keys_dir, chosen at open. keys_dir must neither be inside nor contain the database directory (D9: outside RocksDB). StoreOptions.cleanup (background or prioritized) carries the other D19 flag; together they give configurations A-D.

## ADR-13: Erasure steps 4-5, configurations A-D, Gate-2 test choices (P4b, Prompt 9)

Status: accepted (Working rule 1: recommended option taken, no stop).

1. M value (audit_meta, key 'M'‖token): 40 bytes = token (16) | request_id i64 | erased_at i64 (the tombstone batch's T) | versions_erased u64 (S.version_count at step 5). Written in the tombstone batch; read by `status_by_token`.
2. The X entry's state follows the Q state from step 3 on (written in the same batch as each Q change).
3. Configurations A and C (encryption off): step 4 has no key to remove; it still commits KEY_REMOVED with key_removed_at, so the Q layout and state machine are the same in all configurations. The skip is visible only in the audit event (Prompt 11).
4. Step 4 runs under the subject's exclusive lock: Remove the key file (zeros, fsync, unlink, fsync dir; a missing file counts as removed, so a crash between remove and commit recovers), then commit KEY_REMOVED. Step 5 takes the external-ID stripe, then the subject lock (ADR-8 order), and commits one WriteBatch: DeleteRange over versions, V, R and H; Delete E and S; Put M; Q = CLEANUP_PENDING with tombstoned_at; X.
5. The external ID is kept only in memory (per request) after step 5, for the cleanup file check (D22); it is never written back to disk.
6. Failpoints: erasure.step4.{before_write, after_remove, after_write}, erasure.step5.{before_write, after_write}, in addition to ADR-11's step 1-3 points. T8 kills a child process with SIGKILL at each of the eleven points, encryption on and off (22 runs).
7. Test labels: the roadmap's P5 gate names T14 and T20 for the scheduler and T19 for the audit log, but evaluation.md's content is T19/T20 = scheduler and T14 = audit. Tests are assigned by content (the docs win).
8. Until the cleanup scheduler exists (Prompt 10), erasure tests rest at CLEANUP_PENDING (kRest).
9. T9 uses ConcurrencyThreads() writers (FL_JOBS, minimum 2) instead of eight (ADR-8 item 7, thermal cap). Writers run until the erasure finishes; the version scan just before step 5 reads raw version keys (the key is already removed in config B/D, so a decrypting read is impossible there).
10. Replayer: all spec section 3 operations except verify_log and inspect_files (Prompts 11-12). In deterministic mode it waits for the erasure worker to go idle after each line, outside the timed span, so request states are deterministic (T15). Erasure traces use retention within 60 days of the base date so requests reach several states.

## ADR-14: Cleanup scheduler and file check (P5a, Prompt 10)

Status: accepted (Working rule 1).

1. Scheduler (C, D): EDF queue keyed (deadline, authorized_at, request_id); B = StoreOptions.cleanup_budget worker threads (default 1, spec section 7); each runs one group at a time, so at most B jobs run. Tests and fl_bench keep B within FL_JOBS. A group: flush every column family (default included, wait = true), CompactRange (bottommost kForce, exclusive_manual_compaction = false so B jobs can compact at once) on each range of SubjectCleanupRanges, then the file check per job. Pass: Q COMPLETED with completed_at, X follows. Fail: attempt + 1 (one sync Q write), NEEDS_ATTENTION from cleanup_max_attempts (10) on, retried after cleanup_retry_ms (1 s) with a fresh flush and compaction; retries continue after NEEDS_ATTENTION.
2. The file check is implemented in this prompt because COMPLETED depends on it (D15); Prompt 12 adds inspect_files, the A/B poller and T11-T13. Until then A and B rest at CLEANUP_PENDING.
3. Range deletions: SstFileReader's public API does not expose range-tombstone endpoints, so a live SST with num_range_deletions > 0 whose key range overlaps a cleanup range counts as a hit (conservative: it can over-report, never under-report; a pass still means no tombstone of the subject survives).
4. After compaction the job calls DisableFileDeletions + EnableFileDeletions, which runs a full obsolete-file purge in that thread. Without it, GetSortedWalFiles lists the pre-flush WAL (obsolete, not yet deleted) and the check fails WAL_HITS. The check itself still counts every listed file.
5. Preconditions: SNAPSHOT_OPEN when rocksdb.num-snapshots > 0 (every engine read and iterator holds a snapshot, so this covers open iterators); CHECKPOINT_PRESENT when the database directory has any subdirectory (the engine creates none; RocksDB checkpoints are directories). SNAPSHOT_OPEN counts as a failed attempt like any other failure (spec step 7). Open question: under continuous reads the check may starve (team to decide if needed).
6. Coalescing: when the head job's deadline is within now + coalesce_window_us (5 s) and at least one other queued job's is too, all such jobs form a candidate; GetApproximateSizes (files + memtables) summed over one [smallest start, largest end] span per column family; at most coalesce_max_bytes (128 MiB) -> one merged group (one CompactRange per column family), otherwise the head runs alone and the rest stay queued in deadline order. T20's "above the limit" case scales the limit down to 64 KiB (about 1 MiB of data instead of 128 MiB+); the below-limit case uses the default.
7. The external ID is searched as bytes in WAL files (spec section 7). Short IDs can match unrelated bytes and cause retries; tests of the scheduler use distinctive IDs.
8. DEADLINE_MISSED and CLEANUP_CHECK_FAILED are counted in CleanupStats (deadline_missed, last_lateness_us, checks_failed) until the audit log (Prompt 11) records them as events.
9. Failpoints: cleanup.job_start, cleanup.skip_compaction (an armed error skips flush and compaction, not the check; T12), cleanup.before_complete. T8 now kills at 13 points (steps 1-7), encryption on and off.
10. Recovery: CLEANUP_PENDING requests are queued on open with the external ID unknown (compaction covers the whole E prefix; the check covers token-keyed data only; external_id_checked = false, D22).

## ADR-15: Audit log (P5b, Prompt 11)

Status: accepted (Working rule 1).

1. Location: StoreOptions.log_dir (CLI --log). Log = <log_dir>/log/audit.jsonl, checkpoint = <log_dir>/checkpoint/checkpoint ("seq hash_hex\n"; tmp, fsync, rename, fsync dir). Directories 0700, files 0600. log_dir must be outside the database directory. Empty log_dir = no audit (unit tests only).
2. Event codes (canonical byte "event_type code"): spec section 8 table order, 1 ERASURE_REQUESTED ... 15 RETENTION_CHANGED; plus 16 ERASURE_CANCELLED for ADR-11's cancel (not in the spec table). resume_erasure writes no event.
3. Line format: {"seq","real_time","event_type" (name),"request_id","token" (hex),"details" (canonical),"prev_hash","hash"} in that order; real_time = StoreOptions.real_time_us (injected in tests, so the demo log is deterministic). Hold and retention events carry request_id 0 and the subject's token.
4. Details: POSTPONED {"HOLD_ACTIVE":n,"RETENTION_ACTIVE":m,"recheck_day":"YYYY-MM-DD" or null}; AUTHORIZED and CLEANUP_QUEUED {"deadline"}; TOMBSTONED {"versions_erased"}; CLEANUP_STARTED {"attempt"}; CLEANUP_CHECK_FAILED {"attempt","reason" = file-check outcome}; DEADLINE_MISSED {"lateness_us"}; CLEANUP_COMPLETED {"duration_us","entries_scanned","external_id_checked","files_scanned","hits"}; HOLD_* {"scope"}; RETENTION_CHANGED {"retention_until"}.
5. Each event is appended right after its durable write (before the step's after_write failpoint), with an fsync per event. Hold/retention events are appended after the commit mutex is released (still under the subject lock).
6. Verification order per line: MALFORMED (parse; seq = previous + 1), HASH_MISMATCH (recomputed hash, seq = the event's), CHAIN_BREAK (prev_hash != previous hash, seq = the event's), SEQ_GAP (seq = the missing one); then the checkpoint: CHECKPOINT_MISMATCH with seq = min(checkpoint seq, last seq) + 1 when they differ, or the checkpoint seq when only the hash differs. No log and no checkpoint = OK with 0 events.
7. Crash rule: on open, before steps resume, every Q entry's implied events (by its stored timestamps) missing from the log are appended in step order with details + "recovered": true. A recovered CLEANUP_COMPLETED has zero counts and external_id_checked = false. DEADLINE_MISSED and CLEANUP_CHECK_FAILED are not implied by a state and are not recovered.
8. A crash inside an append (torn line, or line written but checkpoint not yet) is reported by verify_log (MALFORMED / CHECKPOINT_MISMATCH); the engine does not repair it, since a repair could also accept a forged tail. On open, a torn last line is left as is and new events start on a new line. Failpoint audit.before_append (T8) loses one append to test the crash rule.
9. No new commit types: events carry no transaction time, so the restart floor is unchanged.

## ADR-16: Background polling, inspect_files, T11-T13 (P6a, Prompt 12)

Status: accepted (Working rule 1).

1. A and B: step 5 registers the job with the poller; no flush, no compaction. StoreOptions.filecheck_poll_ms (default 0 = off, opt-in like recheck_poll_ms; serve and fl_bench set 1000 = once per second) runs PollFileChecks on a thread; tests call PollFileChecks() directly, so runs under SimClock stay deterministic. The first poll of a request writes CLEANUP_STARTED (attempt 0); a pass writes COMPLETED, DEADLINE_MISSED if late, and CLEANUP_COMPLETED. A failed poll is not an attempt: no Q write and no CLEANUP_CHECK_FAILED event. A Q write every second would put the token back into the WAL and could stop A/B from ever passing; the spec's A/B text says "poll until it passes or T_max". The last result is in last_file_check.
2. inspect_files(token) runs the section 7 check with no state change. It uses the external ID only if this process read it at step 5; otherwise external_id_checked = false.
3. Observation (not a choice): with the pinned options, A/B completion needs the WAL that holds the step 3-5 writes to become obsolete. That needs every column family flushed, including audit_meta (only M markers), which RocksDB forces only once total WAL size passes max_total_wal_size (by default 4 x the total write buffers). In T11, A and B complete after about 462,000 small inserts of traffic (about 10 s). This is the expected cost of background cleanup that E2 measures; it is not a bug.
4. T11's fingerprint: the 32-byte canary in every payload (A, C), and the first 32 ciphertext bytes of one version (B, D). After COMPLETED, every file in the database directory is searched; managed files (.sst, .log) must have zero hits. In this run no other file had any either.
5. T12 uses the cleanup.skip_compaction failpoint (C, D); for A/B a test shows the poll failing with WAL_HITS and counting no attempt. T13 holds a raw RocksDB snapshot (SNAPSHOT_OPEN), then releases it and the request completes. A subdirectory of the database directory gives CHECKPOINT_PRESENT.
6. The replayer runs inspect_files (subject_ref), so every trace operation of docs/trace-schema.md is now implemented.

## ADR-17: Snapshot floor, demo step 4, canary in corrections (P6b, Prompt 13; items 1-2 decided by the team)
1. Snapshot check (supersedes ADR-14's "any open snapshot" rule). Only a snapshot opened before the erasure's block commit (step 3) can fail the check with SNAPSHOT_OPEN. A later snapshot cannot see the subject's data as readable: every read after the block returns ERASED. The engine records the RocksDB sequence number of the block commit (in memory). The check compares it with the property rocksdb.oldest-snapshot-sequence and fails only if the oldest snapshot is older. After a restart the floor is the sequence number at open, because no snapshot outlives the process. If the property cannot be read, or the token has no known request (inspect_files), the check stays strict. Test T13.SteadyReadsStartedAfterTheBlockDoNotDelayCompletion (C, D): readers start after the block and keep at least one snapshot open in about 90% of samples; the request still completes at the first check. The deliberate failure (the old rule) fails it.
2. Demo step 4. The demo text must list every blocker. On 2027-03-15 that includes the advisory note, whose retention_until is 2027-03-31. docs/PROMPT_PLAN.md (Prompt 15): demo.expected is not locked until step 4 matches the engine output.
3. Canary in corrections. Every version of a canary record carries the record's 32-byte canary: the canary from the insert line, then the correction's own canonical JSON and filler (BuildPayloadWithCanary; same PRNG rule, no canary draws). A correction of a record without a canary has none. Why: spec section 11 says test subjects carry the canary "at the start of every payload". Under the old rule (a canary only where the line sets canary: true), corrections of a canary subject's records had no canary. T17 and the file check search for the canary, so they would then miss those versions: a corrected value could survive in an SST and the check would still pass. With the rule, a hit anywhere means some version of the subject survived. Tested by Replayer.CorrectionsOfACanaryRecordCarryItsCanary.
4. T17 checks the following after COMPLETED, in all four configs: a read-only dump of every column family; the M entry is exactly 40 bytes (token, request_id, erased_at = tombstoned_at, versions_erased); the external ID and the big-endian record_ids appear in no key or value; the raw token appears only in the X key, the Q value and M (3 places); in the audit log the token appears only as hex in the "token" field, and the external ID and record_ids never appear. Deliberate failure: step 5 leaves the R range in place, and T17 fails.

## ADR-18: Statistics export, fl_bench, trace generator, manifest (P6b, Prompt 13)
1. Engine statistics. Store::StatisticsJson() returns one canonical JSON object:
   - every RocksDB ticker;
   - per column family: files per level L0-L6, total and live SST bytes, estimated keys;
   - the deepest level that has files;
   - the files in the DB directory by type (sst, wal, manifest, options, info_log, other) with count and bytes;
   - the cleanup counters;
   - logical_bytes_written;
   - audit append errors.
   logical_bytes_written is the encoded version key (32 bytes) plus the plaintext payload of every successful insert_record and correct. It counts only the caller's new version, not the split remainders, which are engine overhead; it is the denominator of write amplification. Failed calls do not count.
2. Erasure milestones. When a request's state commit returns, the engine stores steady_clock time per state (first occurrence only, in memory, this process only): REQUESTED, AUTHORIZED, ACCESS_BLOCKED, KEY_REMOVED, CLEANUP_PENDING (= t_tombstoned), COMPLETED (= t_clean). The commits come after the durable write and, for key removal, after the directory fsync, as Evaluation section 4 requires. fl_bench leaves t_key_removed empty in A and C, where no key exists (D19).
3. fl_bench runs one Evaluation section 4 run:
   - Fresh db, keys and log directories under OUT/work.
   - The simulated clock starts at the trace header's optional start_day (default 2027-01-01; readers ignore unknown header fields, so old traces still parse).
   - Load phase, then flush every column family and WaitForCompact, then warm-up and measure.
   - One worker per trace thread, at most --threads.
   - The file-check poller is on (--poll-ms, default 1000) for A and B.
   - Observation lasts until every request is COMPLETED or T_max (--tmax-s, default 600) after the last t_request.
   - Outputs: latency.csv; erasure_timeline.csv (microseconds since the replay origin, one row per request_erasure line, with a censored flag); statistics.json; summary.json (status counts per op, verify_log result, validity); manifest.json.
   - Then the work directories are deleted (--keep keeps them).
   - A run is invalid, and the exit status is 1, if any operation returns something other than OK, ERASED, NOT_FOUND or SUBJECT_ERASING.
   - The manifest holds:
     - CPU model and online cores, the cgroup cpu.max quota, RAM, disk model, OS, kernel;
     - compiler, build type and flags;
     - RocksDB, OpenSSL and forgetlsm versions;
     - the git commit and a dirty flag, read at run time from the source tree;
     - the trace path, its SHA-256 and the seed;
     - the configuration flags and the pinned RocksDB options;
     - page_cache_dropped (fl_bench never drops the cache; run_all.sh passes --caches-dropped when it did).
4. scripts/gen_traces.py (standard library only, seeded, byte-identical output for the same arguments) builds the Evaluation section 3 workload:
   - Load phase on thread 0: the inserts at the start day with retention_until = the start day, so every target is eligible at the burst.
   - Corrections ordered by transaction day, with advance_clock lines. The corrected valid day is uniform within the record's first year; the delay is 1-365 days.
   - Warm-up and measure, round robin over 4 threads, with the 90/10 mix and the read split of the table.
   - advance_clock(1) every 10,000 measured operations.
   - The burst at measured operation --burst-at, half the measured phase by default (100,000 of 200,000).
   - Erasure targets are 5% of the subjects, chosen at random; their records carry the canary.
   - After the burst, foreground operations choose subjects uniformly among the other subjects. Otherwise reads of erased subjects (fast ERASED or NOT_FOUND returns) would mix into the read-latency metrics.
   - Presets: default (10,000 subjects, 120,000 load operations) and small (200 subjects, about 8,000 lines, for the Gate 3 test).
5. Deferred to P9 (run_all.sh): the space-amplification sample at burst start (fl_bench writes statistics only at the end of observation), sync plus page-cache drop between runs, and three runs per cell.

## ADR-19: CLI and serve (P7a, Prompt 14)
1. One executor. src/cli/commands.cpp (library forgetlsm_cli) runs every operation for both the CLI and serve. It returns status, a JSON result and the text the CLI prints, so the presenter mode can show the CLI's exact output from a serve process. That matters because the bridge holds the database open, and RocksDB allows one process per directory.
2. CLI argument syntax (spec section 10 fixes only the command words):
   - Named flags (--ext, --record, --valid-from, --valid-to, --retention-until/--until, --payload, --policy-class, --v, --k, --scope, --days, --to, --stop-after).
   - A positional for single-id commands (erase resume|status|cancel ID, hold release ID, erase request EXT, token-status TOKEN, inspect-files TOKEN).
   - k accepts microseconds or a date (its midnight UTC, D12).
   - Defaults: --clock real, --encrypt on, --cleanup prioritized.
   - Exit status: 0 OK, 1 another engine status (a failed verify-log included), 2 usage.
   - Arguments are checked in a fixed order, so the first missing one is named.
3. Each CLI invocation is an open, a wait-until-idle, the operation, another wait-until-idle, and a close. A command therefore sees the resting state left by recovery, and demo step 7's "restart" is simply the next invocation.
4. The simulated clock persists in <log>/sim_clock (one ISO date; tmp then rename). If the file is missing, the clock starts at --sim-start (default 2027-01-01). It goes in the log directory because the keys directory must hold only key files (demo step 8 lists it) and the database directory only RocksDB files.
5. --hold-cleanup and StoreOptions.cleanup_start_paused open the store with the cleanup scheduler paused: jobs, including those recovery queues, wait. Demo steps 8-9 need this: erase resume runs steps 4-5, inspect-files shows positive hits, and the next normal invocation runs the cleanup job. serve exposes the same switch as cleanup_pause.
6. Extra read-only commands for consoles. None changes stored state:
   - describe / describe_subject: the token, records with retention_until and policy_class, and holds, under the shared lock and the erasure check (Store::describe_subject, new);
   - erase list / list_requests;
   - clock show / clock_now;
   - log events / audit_events: the log's JSON lines; a line that no longer parses is returned raw and marked malformed;
   - stats / statistics.
7. JSON carries 64-bit ids (record_id, version_id, hold_id, request_id; about 4.6e17 for record ids) as decimal strings, because JavaScript numbers are exact only to 2^53. Transaction times are below 2^53 and stay numbers.
8. Latency in erasure_status comes from this process's steady_clock milestones (ADR-18 item 2), per segment (authorized->blocked, blocked->key_removed, tombstoned->clean). It is null when a step ran in another process. In text these are "timing ..." lines, which the demo comparison masks. The spec's end-to-end latency metrics are fl_bench's. With stop_after=block, the demo's end-to-end interval would include the presenter's pause.
9. serve turns on the file-check poller (1 s), and with --clock real the recheck poll (1 s). Requests run one at a time. "wait": false answers without waiting for idle. The protocol is in docs/protocol.md.

## ADR-20: demo sessions (P7b, Prompt 15, in progress)
1. `forgetlsm ... session` keeps one engine process open for many CLI commands. Each stdin line is a JSON array of command words, optionally starting with "--json". The output is the command's text, then "@@end RC". It uses the same parser and executor as the CLI. New command words: `cleanup pause` and `cleanup run` (op cleanup_pause).
2. Why: every separate CLI invocation reopens RocksDB, and each open flushes the recovered WAL into a new L0 file (pinned options). About 25 invocations into the demo, automatic L0 compaction had already applied the step 5 range tombstone, so step 9's first inspect-files found 0 hits before the cleanup job ran. With sessions, steps 1-6 run in one engine process; step 7 stops the engine and starts a second one (the restart is real and visible); steps 7-10 run in the second.
3. Step 9 uses `cleanup pause` before `erase resume` (step 8), then inspect-files (SST_HITS, positive), then `cleanup run`. The timing lines in erase status then come from the same process: authorized->blocked (step 6), blocked->key_removed, and tombstoned->clean.
4. OPEN, needs a team decision: step 9's second inspect-files. Evaluation section 2 expects 0 hits after COMPLETED. Spec section 7 says inspect_files "is meaningful only before COMPLETED: afterwards the Q, X and M entries legitimately contain the token, so WAL hits can be non-zero". The engine follows the spec: after COMPLETED it reports WAL_HITS 1, the COMPLETED Q write. demo.expected is not locked until this is decided.

## ADR-21: Demo step 9 after COMPLETED (P7b, Prompt 15; decided by the team, Option A)
The engine is unchanged; inspect_files follows spec section 7 ("meaningful only before COMPLETED"). Demo step 9 now does the following, and evaluation section 2 step 9 is reworded to match:
- inspect-files before cleanup shows positive hits (SST_HITS);
- `cleanup run`, then erase status shows COMPLETED;
- the demo prints the cleanup job's own check from its CLEANUP_COMPLETED log event (hits 0, files and entries scanned, external_id_checked);
- inspect-files after COMPLETED reports WAL_HITS 1, with a one-line note that this hit is the COMPLETED state record itself (its Q entry holds the token), which the spec allows.
This closes ADR-20 item 4.

## ADR-22: PostgreSQL results catalogue (P7b, Prompt 15)
1. Six tables (overview C13) in analysis/schema.sql. Ids are serial; uniqueness is by natural keys.
   - experiment(experiment_id, question, varies, measures, configs): E1-E6 from evaluation section 3, plus PILOT.
   - configuration(configuration_id, name, encrypt, cleanup, cleanup_budget, coalesce, cleanup_deadline_s, filecheck_poll_ms), unique by the swept factors.
   - environment(environment_id, fingerprint, then every manifest field from the CPU to the pinned RocksDB options as jsonb): one row per distinct manifest; fingerprint = SHA-256 of those fields.
   - run(run_id, run_label, experiment_id, configuration_id, environment_id, trace and seed, threads, start_day, tmax_s, page_cache_dropped, operation and request counts, validity, durations, verify_log, deepest_level_with_files, loaded_at).
   - erasure_timeline(run_id, seq, request_id as text, state, t_request .. t_clean, censored).
   - metric(run_id, window, op, name, value, unit).
2. analysis/load_catalogue.py uses only the standard library and pipes SQL into psql (ON_ERROR_STOP, one transaction), so there is no new Python dependency. --init creates the schema; reloading a run label replaces that run; --schema chooses the namespace (the test uses a throwaway schema).
3. Metrics follow evaluation section 5, computed from the measured phase only. fl_bench's summary.json now records phase_start_us per phase.
   - Per op and window (all, baseline, burst, after): count, median, p95, p99, by nearest rank.
   - Run level: logical bytes, flush, compaction and WAL bytes, write amplification, block / access-removal / managed-file latency medians "of completed", completion fraction, throughput (only when every request completed), and deadline-miss fraction (C, D).
   - Space amplification needs the burst-start sample deferred to P9 (ADR-18 item 5).
4. tests/e2e/catalogue.sh (ctest catalogue) loads B and D small runs and checks every table. It exits 77 (ctest SKIP) when psql cannot reach the forgetlsm database, so a machine without PostgreSQL still passes the suite.
5. Pilots (team decision 2026-11-19): 1,000 and 10,000 subjects in config D only; the 100,000-subject pilot was not run. Results in ADR-23.

## ADR-23: Pilot results and a cleanup defect (P7b, Prompt 15; DECIDED 2026-11-19: (c) time-boxed, then (a))
Pilot, configuration D, default workload (scripts/pilot.sh, results/pilot/):
- 1,000 subjects: 232,776 operations, replay 13.0 s, 50/50 requests COMPLETED, deepest level L2.
- 10,000 subjects: 341,265 operations, replay 48.4 s, only 1/500 COMPLETED by T_max (10 min), deepest level L2, valid run (no unexpected status). Wall time 649 s.
- 100,000 subjects: not run (team decision 2026-11-19: skipped; see ADR-22).
Defect: the C/D cleanup livelocks when many subjects are tombstoned at once.
- In the 10k run's audit log, 2,358 of 2,359 CLEANUP_CHECK_FAILED events are SST_HITS with detail "range deletion in <file>".
- Reopening the kept database with no traffic and letting recovery run every job for 10 minutes gave 8,299 more failed checks (attempt counts above 570) and still 1 COMPLETED.
- Cause in the check: ADR-14 item 3 counts any SST with num_range_deletions > 0 whose key range overlaps the subject as a hit, because the pinned RocksDB's public API (SstFileReader) does not expose range-tombstone endpoints. Spec section 7 asks for endpoint precision ("a range-deletion endpoint inside a cleanup range counts as a hit"). With hundreds of tombstones in flight, the files keep holding range deletions of other subjects (why the per-subject kForce compactions do not clear them is not yet understood), so the check never passes.
- It did not show up in T11-T20 (one or a few subjects) or in the 1k pilot (50 requests).
Decision needed before the core freeze (src/engine changes):
- (a) After a range-deletion hit, compact the flagged file's whole key range;
- (b) determine tombstone endpoints precisely, by reading the SST's range-deletion block through RocksDB internals or another method;
- (c) investigate first why bottommost kForce compactions keep other subjects' range tombstones.
Investigation (option c, 45-minute box, 23:20-00:05). Fast repro: 10,000 subjects, 200 erasure requests, config C, T_max 20 s: 2/200 COMPLETED (28 s).
- H1 "CompactRange fails or is refused": logged its Status on every call: always OK. Rejected.
- H2 "a snapshot keeps the tombstones": logged kNumSnapshots/kOldestSnapshotSequence at each check: 0 snapshots in almost every failing check. Rejected.
- H3 "the forced range does not reach the files' level": on a copy of the stuck DB, CompactRange(kForce) on one subject's policy_state range moved the overlapping L0 files and the L1 file into one L1 output (classic sizing makes L1 the bottommost populated level); exclusive_manual_compaction made no difference (4/200). Rejected.
- H4 "the hit files are other subjects' tombstones not covered by this job's range": confirmed. At each failing check the flagged file was an L0 file flushed AFTER this job's compaction, holding range deletions of the subjects tombstoned meanwhile (L0 files cover wide key ranges, e.g. 0x48.. to 0x58.., so they overlap almost every subject). With hundreds of tombstone batches arriving, every check sees a fresh such file, and the conservative rule of ADR-14 item 3 counts it.
- A precise fix (endpoint reading, option b) needs internals outside the pinned public API, so not small. Implemented option (a).
Change (src/engine/cleanup.cpp, filecheck.{h,cpp}, store.h, stats.cpp): FileCheckResult records range_deletion_hit and hit_cf. After the job's flush and per-range compactions, while a pre-check fails only by the range-deletion rule, CompactRange(kForce) the flagged file's whole key range and look again, at most 4 rounds; the counted check then decides as before. The rule itself is unchanged, so a real hit still fails. New statistic cleanup.escalated_compactions.
Regression test: tests/e2e/cleanup_burst.sh (ctest cleanup_burst): 10,000 subjects, 200 simultaneous requests, C and D, all 200 must complete within 120 s. Old code: 4/200 in C and D (deliberate-failure check with the loop disabled). Fix: 200/200 in both (20 and 22 escalations).
Write amplification, 1k pilot D, (flush + compaction bytes written) / logical bytes written: 32.93 before, 39.68 after (+20.5 %, 16 escalated compactions). One run each; the escalation also cut CompactRange calls from 468 to 322.
Pilot rerun, config D, after the fix:
- 1,000 subjects: 232,776 operations, replay 13.0 s, 50/50 COMPLETED, wall 15 s.
- 10,000 subjects: 341,265 operations, replay 45.7 s, 500/500 COMPLETED (observe 17.5 s, 52 escalations), wall 65 s, deepest level L2, write amplification 83.7.
Item 2, found while running the gate (make test in parallel with the fresh-clone ci.sh): T13.SteadyReadsStartedAfterTheBlockDoNotDelayCompletion failed 2 of 15 runs under CPU load with attempt 1, reason SNAPSHOT_OPEN, with or without the change above. Cause: the file check read kNumSnapshots (> 0), a reader released the last snapshot, and kOldestSnapshotSequence then read 0, below the floor. Fix (filecheck.cpp): when the oldest reads 0, count again (at most 3 times); a count of 0 means no snapshot is open. After the fix: 30/30 under the same load. The test's failure message now includes the audit log's CHECK_FAILED lines (the assertion is unchanged).
Core freeze (2026-11-20): after these changes the gate passed at 9197817 (make test 265/265, make tsan 100 passed with 0 warnings, fresh-clone ci.sh PASS); nothing under src/engine changes after this commit.

## ADR-24: FastAPI bridge (P8a, Prompt 16)
1. One `forgetlsm session` process per bridge (ADR-20), config D and the simulated clock by default; every call sends one CLI command line with --json and reads up to "@@end RC". Each reply carries the CLI command as typed, the exit status, the engine status, the structured result and the exact CLI text, so the presenter mode shows the real CLI output. No engine change was needed (the core is frozen).
2. Endpoints as CLAUDE.md lists, plus GET /api/erasure/{id} (one status read). GET /api/query takes ext alone (the subject and every record's history, for the timeline) or ext, record, mode and the times that mode needs (v for valid and bitemporal, k for known and bitemporal; extra times are not sent). POST /api/demo/0 restarts the demo on fresh directories; steps 1-10 must run in order (409 DEMO_ORDER otherwise).
3. The demo steps are re-implemented in bridge/forgetlsm_bridge/demo.py with the same commands and lines as scripts/demo.sh; the test runs all ten through the API and compares the masked transcript with the locked tests/e2e/demo.expected, so the two cannot drift apart. Step 7 restarts the engine process; steps 8 and 10 touch only the key-directory listing and one byte of the audit log, as demo.sh does.
4. The bridge validates inputs before the engine sees them and answers 400 {"error": {"code": "INVALID_INPUT", "field", "message"}} with a sentence naming the expected form. Engine statuses (NOT_FOUND, ERASED, SUBJECT_ERASING, ...) are answers, not errors: 200 with the reply. A dead engine gives 503 ENGINE_UNAVAILABLE.
5. WS /api/events sends {"type": "hello"}, then one {"type": "command", ...reply} per engine command and one {"type": "audit", "event"} per new audit event, found by polling `log events --after-seq` once per second (cleanup finishes in the background).
6. GET /api/results/{E1..E6|PILOT} lists runs under results/<experiment>/ that have a summary.json written by fl_bench, with "measured": true; 404 NO_RESULTS when there are none, so the UI shows its labelled fixtures only then.
7. Packages pinned in bridge/requirements.txt, installed in bridge/.venv (gitignored): fastapi 0.115.6, uvicorn 0.32.1, httpx 0.28.1 (test client), pytest 8.3.4. ctest `bridge` runs the 17 tests and skips (77) without the venv.
8. (Prompt 17) uvicorn serves WebSockets only with a WebSocket library installed; FastAPI's TestClient does not need one, so the 17 API tests missed it and the live /api/events answered 404. Added websockets 14.1 to bridge/requirements.txt and bridge/tests/test_live_server.py, which starts a real uvicorn server and connects a real WebSocket client (fails without the library).

## ADR-25: Console foundation and Timeline (P8b, Prompt 17)
1. Theme: light and high contrast, by the team's Prompt 17 instruction ("Light, high-contrast theme, large text"). This replaces the dark "strata" ground of CLAUDE.md "UI"; the palette roles are kept (teal = valid/current, amber = hold/postponed, red = erased/tampered), plus blue for focus only. IBM Plex Sans and Mono come from @fontsource packages so the console works offline on a projector. Base text 20 px; layout checked at 1280x720.
2. Packages (ui/package.json, exact versions; all inside ui/): react and react-dom 18.3.1, d3-scale 4.0.2, d3-array 3.2.4 (CLAUDE.md stack), @fontsource/ibm-plex-sans and -mono 5.1.1; dev: vite 5.4.11, @vitejs/plugin-react 4.3.4, typescript 5.6.3, vitest 2.1.8, jsdom 25.0.1, Testing Library (react 16.1.0, dom 10.4.0, user-event 14.5.2, jest-dom 6.6.3), playwright 1.49.1 (screenshots; Chromium in ui/.browsers). Framer Motion waits for the erasure animation (Prompt 18).
3. Timeline grid: valid time across, transaction time up. Half-open intervals: a closed end is drawn at the exact coordinate of the end value, so adjacent intervals share one edge; included start edges are solid, excluded end edges dashed, open ends run to the plot edge with an arrow. The transaction axis is piecewise linear between the record's distinct commit times (one band per gap, one "open" band on top), so commits on the same simulated day stay apart and in order; tick labels show the day and the µs offset for same-day commits.
4. The UI never decides which version a read returns. "Read as of" calls GET /api/query (mode bitemporal) once per record and highlights the version_ids the engine returned; the reply's CLI command and exact text are shown under the answer. Transaction time is entered as a day and means the start of that day (UTC), as the CLI's --k does.
5. Erased or blocked subjects: the engine shows no versions, so the UI draws none (no cached shapes or values). ERASED (after the block) and NOT_FOUND after the tombstone get a red panel; the subject's erasure request is found by the token the engine showed earlier, kept in sessionStorage for the browser tab. Without that token, NOT_FOUND says the ID may have been erased.
6. Client validation mirrors the bridge (YYYY-MM-DD, real calendar dates, years 1970-9999, required, subject ID pattern); the bridge's 400 messages appear next to the field they name. The transaction day may be after today (demo step 3 reads k 2027-03-11 on 2027-03-10).
7. Routing by URL hash (#/timeline ...). Status bar: connection state from the WebSocket (retry every 2 s) and the simulated day from GET /api/state, refreshed after every engine command or audit event.

## ADR-26: Design pass (P8b, Prompt 17b)
1. Theme: dark "strata" is the default again, with a light theme toggle (sidebar; saved in localStorage `forgetlsm.theme`, applied before the first render). This replaces ADR-25 item 1 (light only), at the Prompt 17b instruction. Palette roles are unchanged: teal = valid/current, amber = hold/postponed, red = erased/tampered, blue for focus only.
2. Design system in ui/src/design/: tokens.css (colour roles for both themes, type scale 12-34 px, spacing, radii, shadows, motion durations 150/220/300 ms, layout sizes), base.css (buttons, fields, cards, chips, banners, skeletons, tooltips, toasts, tabs, empty states, keyframes), theme.ts. Every screen uses only these tokens. Icons: lucide-react 0.468.0 (one new package, inside ui/). Laptop sizes: designed for 1440x900; also checked at 1280x720 (the nav, terminal and stats grid shrink at narrower or shorter windows).
3. Local assets only: IBM Plex Sans/Mono come from @fontsource and are bundled into ui/dist. Checked on the build: the only http(s) strings are XML namespace identifiers and React's error-decoder text. Neither is fetched, and there is no remote url() or @import.
4. Motion, 150-300 ms: version bars grow in from their valid start, screens fade and slide on navigation, newly seen versions and table rows flash once, buttons have hover/focus/pressed states, skeletons show while loading, toasts confirm results and report errors. With prefers-reduced-motion all durations become 0.
5. The CLI output is now an "engine terminal" drawer pinned to the bottom. It is open by default, collapsible (the state is saved in localStorage) and doubles as the status bar (connection, simulated day, demo step). It shows every command the bridge runs with its exact output and exit code, minus the console's own polling (clock show, erase list, log events). Commands are classified in src/lib/commands.ts: only engine-changing commands, audit events and demo steps trigger a refresh. Without this filter the state polling refreshed itself in a loop.
6. A screen's first load waits until the event socket has connected, so its commands reach the terminal.
7. Many records: tabs per record plus "All records", a compact two-column wall of smaller grids. As-of reads for all records run in parallel (Promise.all). Wide labels and long payloads are cut with an ellipsis; the full text is in a tooltip or the version table.
8. The transaction axis is unchanged (equal bands between commits). An info tooltip explains that band height is not proportional to time. Grid coordinates snap to 1/8 unit, so adjacent edges compare exactly.
9. Overview screen (default route) uses existing endpoints only (GET /api/state, WS). It shows the simulated day, the configuration, pending and completed erasures, the recent requests, the audit event count and demo progress. Subject count: no endpoint lists or counts subjects, so it shows "not reported" with an explanation instead of a number. Adding one is a bridge change, left for a later prompt.
10. Keyboard: a skip link, a visible focus ring on every control, and roles plus aria-selected on the tabs. The screenshot script tabs through all seven screens and writes docs/screens/focus-audit.txt (0 elements without a ring).

## ADR-27: Records, Erasure, Audit chain and Demo screens (P8c, Prompt 18)
1. New bridge endpoints, each a thin wrapper of one `forgetlsm session` command with a test (bridge/tests/test_api_p18.py) and documented in docs/protocol.md: POST /api/records (insert), POST /api/records/{id}/correct, PUT /api/records/{id}/retention, POST /api/holds, DELETE /api/holds/{id}, POST /api/erasure/{id}/resume, GET /api/token/{token}, GET /api/audit?after_seq=, POST /api/verify/tamper. src/engine is untouched.
2. No GET /api/subjects: the session has no command that lists or counts subjects, and adding one is an engine change (frozen). The Overview keeps "not reported" and says why.
3. Input rules in the bridge (validate.py) and the same rules in the console (lib/validation.ts): dates YYYY-MM-DD and real calendar days; a correction's valid_to is optional and must be after valid_from, because [from, to) excludes its end; payload is a JSON object of at most 4096 characters; policy class 0 or 1; hold scope SUBJECT or RECORD, with a record id only for RECORD; ids are decimal up to 2^64-1. A 400 names the field and the console shows it under that field.
4. Tamper demo without an engine change: the bridge pauses its own engine traffic (bridge lock plus the engine command lock), copies the log, checkpoint and sim clock into a mkdtemp folder (re-reading until the checkpoint is stable), runs a separate one-shot `forgetlsm verify-log` on the copy, flips the first digit of one event's real_time in the copy, verifies again, and deletes the folder. The real log's sha256 before and after is returned and tested unchanged.
5. Terminal drawer: slim one-line bar showing the last command by default (requested); ` toggles it (Ctrl+` inside fields); the top edge resizes it by pointer or keys; open state and height persist in localStorage. The Terminal tests were rewritten for this requested default; none were weakened.
6. Colour: COMPLETED is a success (teal, check icon) on every screen; red only for errors, ACCESS_BLOCKED and tampering. REQUESTED, AUTHORIZED and CANCELLED are neutral. The access-blocked state is labelled "BLOCKED".
7. The single-record grid is capped at clamp(220px, 100vh - 560px, 340px) tall so the grid, legend and as-of answer fit at 1440x900. Version labels are drawn after the as-of crosshair with a halo and moved away from the crosshair line when they would cross it (placeLabel, tested).
8. Stepper mapping (lib/erasure.ts, tested): seven steps from the request timestamps; POSTPONED waits on step 2 (amber, blockers with each retention date and the recheck day); a stop-after-block pause waits on step 4; CANCELLED keeps the steps reached and strikes out the rest; a skipped key removal (config A/C) renames step 4. The stepper updates from GET /api/erasure/{id} on every WebSocket event.
9. Demo presenter: ArrowRight runs the next step (or moves to it), ArrowLeft goes back, R pressed twice within 2.5 s restarts (one press could wipe the demo by accident), Escape leaves presenter mode. Step outputs are kept in sessionStorage for the tab. A step just run counts as done until the engine state catches up (at most 5 s), so a fast second press cannot send the same step twice (that gave a 409 DEMO_ORDER in the screenshot run).
10. Animations are CSS only (staggered stepper, chain sweep, key dissolve into hex), all off under prefers-reduced-motion. Framer Motion was not added (no new dependency needed).

## ADR-28: Results screen, polish and demo reliability (P8d, Prompt 19)
1. Results shows only runs fl_bench wrote: GET /api/results/PILOT lists them (now with `label` and `written_at`), and the new GET /api/results/{experiment}/{run} reduces one run directory to what the screen draws (bridge/forgetlsm_bridge/results.py, tested in bridge/tests/test_results_p19.py against a real small fl_bench run). No sample data or fixtures; with no runs the screen shows an empty state with the bridge's message and the command to make a pilot run.
2. Formulas are the catalogue's (analysis/load_catalogue.py), tested against it: nearest-rank percentiles over the measured phase, and write amplification = (WAL + flush + compaction bytes written) / logical bytes. ADR-23 quoted (flush + compaction) / logical (39.68 for the 1k pilot); with the WAL included the same run is 44.3. The screen and the catalogue use the WAL-inclusive figure and show the three parts separately.
3. Every figure carries the run label: "Pilot run · N subjects · config X · seed S · commit abcdef0 (uncommitted changes)". The subject count comes from the replayed trace's header; it shows "subjects not recorded" when the trace is gone. One run per cell, so no spread is drawn and the banner says so.
4. The run shown first is the newest by summary.json time. All four pilot directories are listed, including D_*_before (the runs before the ADR-23 fix, commit f13f9c6), whose 1/500 completion is shown as measured.
5. Erasure timeline: one row per request on a linear time axis from the first request. The three middle steps take milliseconds against seconds for eligibility and cleanup, so a segment narrower than 3 px is drawn 3 px wide and after the previous one; the note under the chart says so and the tooltip has the exact durations. A separate step-duration chart (log scale, median, p95, max) shows the middle steps to scale.
6. Charts are SVG with d3-scale (already installed); colours are new tokens (--seg-*, --pct-*, --wa-*) in both themes; bars grow in (CSS, off under reduced motion). Keyboard: the timeline is one focusable group (arrow keys, Page Up/Down, Home/End move a row highlight with its tooltip); each bar group, write-amplification part and non-empty LSM cell is a tab stop with its tooltip. Focus audit: 37 stops, 0 without a ring.
7. Polish: the Overview subjects row is removed (it could only say "not reported"). The compact grid's labels are 16 px (ticks 14 px) and the Records preview may be 300 px tall, so labels are about 14 px on screen instead of 9. Toasts sit at the bottom right, above the terminal drawer (its height is published as --terminal-h), so they never cover the screens' top-right buttons. The chain strip scrolls to the newest event without smooth scrolling (also after layout and on resize) and shows "N older events" (compact: "+N") when older blocks are out of view. The screen column is minmax(0, 1fr), so a wide table scrolls inside its card instead of widening the page at 1280 px.
8. Demo reliability (ui/scripts/review.sh): fresh bridge and engine, the ten steps through the Demo screen in presenter mode with the → key, reset with R R, the ten steps again; 10/10 step outputs identical after masking token hex and timing lines; no page errors. Screenshots in docs/screens/p19/ (demo-run1-step01..10, demo-after-restart, demo-run2-step01..10, two review rounds at 1440x900 and 1280x720).
9. The empty-state screenshot is taken by pointing the screen's request at /api/results/E6, which the real bridge answers 404 (no E6 runs); the message therefore names E6.

## ADR-29: Catalogue constraints and the SQL / NoSQL course material (Prompt 19b)
1. analysis/schema.sql gets 25 named constraints (31 CHECK and UNIQUE constraints per schema with the 6 it had). Each restates a rule fl_bench or the spec already guarantees: experiment ids E1-E6 or PILOT; the configuration letter fixes encryption and cleanup mode (A off/background, B on/background, C off/prioritized, D on/prioritized); positive budget, deadline and poll interval; full-length hex for the commit (40), the environment fingerprint and trace hash (64); positive threads; non-negative counts and times; completed + censored = requests (fl_bench writes censored = requests - completed); deepest level -1..6; known request states (the engine's eight plus fl_bench's FAILED); request ids are digits; censored iff not COMPLETED; steps in time order (the tombstone after the key removal, or after the block when there is no key); COMPLETED has t_clean; one row per request id per run; known metric units; no negative measurements.
2. They are added by a DO block only when missing, so `--init` also upgrades a catalogue created before them. CREATE TABLE IF NOT EXISTS would otherwise keep old tables unchanged. The loader is unchanged, and all four pilot runs load.
3. Kept as they were: run.experiment_id stays nullable (the loader's --experiment is optional), and the FKs from run to configuration and environment stay NO ACTION (a configuration or environment in use cannot be deleted). Timeline and metric rows cascade with their run.
4. Test: ctest `catalogue` checks the constraint count (31) and that 17 bad statements are each rejected, naming the constraint (16 new ones plus the timeline FK). Deliberate failure: with timeline_steps_in_order removed, `constraints` and `rejects timeline_steps_in_order` failed.
5. Course material is generated, never typed: scripts/sql_run.py runs docs/sql/practice.md (20 exercises) and docs/sql/queries.sql (12 queries) through psql against schema `pilot` and writes psql's real output (practice.md in place, outputs.txt). scripts/nosql_ops.py writes docs/nosql/operations.md from operations.template.md and a fresh one-shot CLI run. Exercises that change data run inside BEGIN ... ROLLBACK, so reruns give the same output. Answers look runs up by label, not by run_id, because reloading a run gives it a new serial id. The setup starts from DROP SCHEMA pilot so the run ids are 1-4.

## ADR-30: Longer cleanup deadline for the live demo (Prompt 20 pre-step, user decision 2026-11-20)
1. Problem: the deadline is fixed at authorization (spec D13: authorization real time + D_cleanup, default 5 s). In the demo, authorization happens at step 6 and the paused cleanup runs at step 9, so a presenter who talks for more than about 5 s logs DEADLINE_MISSED, and step 10 reports 13 events instead of the 12 in demo.expected.
2. A bridge-only fix was not possible: neither the CLI nor `session` could set D_cleanup, and running step 9's commands early to replay their output later would misreport the timing. The user chose an optional CLI flag.
3. `forgetlsm --cleanup-deadline-s N` (an integer 1..86400) sets StoreOptions.cleanup_deadline_us for the process. It applies to requests that process authorizes, because the deadline is stored in the Q entry at step 2. Without the flag the default stays 5 s, so make demo, demo.expected, fl_bench (which has its own --deadline-s) and every T test are unchanged. The change is in src/cli/main.cpp only; src/engine is untouched.
4. The bridge (EngineConfig.cleanup_deadline_s, default 120) starts its session with `--cleanup-deadline-s 120`, including after the step-7 restart.
5. Tests:
   - bridge/tests/test_demo_deadline.py: a 6 s pause before step 9 gives no DEADLINE_MISSED and 12 events, and step 10 matches demo.expected. A control run with 5 s logs DEADLINE_MISSED and 13 events; it is the deliberate-failure check.
   - tests/e2e/cli_e2e.sh: usage errors, and the deadline stored at authorization = now + 120 s.

## ADR-31: Experiment runner, heat guard and the experiment view (Prompts 20-21)
1. `scripts/run_all.sh` (a wrapper around run_all.py) runs the 46 distinct cells of evaluation.md section 3, three runs each (138 runs):
   - E1: A-D with no erasure (4 cells).
   - E2: erasure fraction 0.1/1/5/10% x A-D (16 cells).
   - E3: C, D at the default plus deadline 1 and 30 s, budget 2 and 4, coalescing on (12 cells, 2 shared with E2).
   - E4: subjects 1,000 and 100,000, and versions 1 and 16, x A-D (16 new cells, plus the E2 5% cells as the 10,000/4 point).
   - E5 reuses the E2 5% cells (burst) and the E1 cells (no burst); E6 reuses the versions 1/4/16 cells. No extra runs.
   Every cell uses one trace per workload shape, seed 42 (gen_traces.py, written once to results/traces/), so configurations and repetitions replay the same bytes.
2. Resumability: each finished run appends one JSON line to results/run_all/manifest.jsonl (cell, run, seed, commit, dirty, outcome, completed/requests, wall time, heat redos). A rerun skips those lines. A run directory without a line is an interrupted run, so it is deleted and redone. Every start, finish, heat event and redo goes into results/run_all/run_all.log.
3. Frozen build: the runs use fl_bench from a detached git worktree at commit 08b406a (/home/sashank/forgetlsm-exp; third_party/rocksdb symlinked and excluded in .git/info/exclude). fl_bench reads the commit and dirty flag from its own source tree when a run ends, so every run records 08b406a, clean, while development continues in the main checkout. The runner script itself runs from the main checkout; it is not part of the measured binary.
4. Heat guard:
   - Before a run, if the package is above 80 C, wait until it is below 70 C.
   - During a run, stop it, cool below 70 C and redo it only when the package stays above 85 C for three consecutive 5-second samples (15 s).
   - Changed after the first minutes: the package jumps from about 60 C to about 96 C for under 5 s on turbo bursts. The single-sample rule aborted two runs in a row and would have stopped the whole script on the third. Single samples above 85 C are logged as HEAT spike and not acted on.
   - A run stopped three times (still hot after two cool-downs) ends the script with exit 3.
5. Page cache: sync, then a write to /proc/sys/vm/drop_caches. Without root the drop fails, so every run records page_cache_dropped = false (evaluation.md: "if permitted; otherwise note that in the manifest"). No sudo.
6. Threads: fl_bench --threads FL_JOBS (3), as in the pilots. The traces have 4 foreground threads (spec), and fl_bench runs at most 3 workers, because of the deliberate 3-CPU quota and thermal cap (ADR-8 item 7). Budget B = 4 in E3 runs 4 cleanup threads inside the same 3-CPU quota.
7. Invalid runs (unexpected status) are redone up to twice. After that they are kept, recorded with outcome invalid, and loaded with valid = false.
8. Catalogue: every finished run is loaded into PostgreSQL schema `experiments` as it completes. It is loaded once per experiment that uses it, under the label `<E>_<cell>_r<n>` (the symlink name), so each experiment's SQL sees its full set of runs. Shared runs (for example the E2 5% cells) appear under several experiment_ids with identical numbers.
9. Results screen: tabs E1-E6 and Pilot. For E1-E6 the bridge's GET /api/results/{E}/cells gives the median of the per-run statistics with the min-max range for each cell (evaluation.md section 4). Run-level censoring: fewer than half completed means "> T_max". A cell's median is censored when the median run is. Censored values are drawn hatched with no number, and A/B erasure times are never shown as numbers. There is a metric picker, an E5 per-second p95 chart and a cells table, and each run can still be opened for its own figures. Tests: bridge/tests/test_experiments_p20.py (hand-built run files, so the test does not load the CPU while experiments run), plus Vitest.
