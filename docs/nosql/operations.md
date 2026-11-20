# RocksDB side: eight operations through the CLI

ForgetLSM keeps its records in RocksDB, a key-value store built on a log-structured merge tree (LSM). There are no tables, rows or SQL here. There are four column families of sorted byte keys, and the engine encodes every fact into a key and a value itself. This page runs the eight operations a user sees (insert, read as of, history, correct, hold, retention, erasure and the file check) through the `forgetlsm` CLI on a fresh database, and says which keys each one writes.

How it was made: `python3 scripts/nosql_ops.py` creates new temporary directories, runs every command below as its own one-shot `forgetlsm` process (configuration D: encryption on, prioritized cleanup; simulated clock starting 2027-01-01), and pastes each real output into this page. Nothing in the output blocks is typed by hand. Each command opens the database, runs once and exits, so every output also shows that the state survived a process restart. The directory options are left out of the printed commands; each one really ran as

```
forgetlsm --db DIR/db --keys DIR/keys --log DIR/log --clock sim [--hold-cleanup] COMMAND ...
```

## The physical layout (from `src/engine/keys.h` and spec section 2)

| Column family | Key (bytes) | Value | Written by |
|---|---|---|---|
| versions | token(16) ‖ record_id(8) ‖ version_id(8) | enc flag, policy class, valid_start, valid_end, tx_start, tx_end, nonce, AES-GCM ciphertext, tag | insert, correct |
| subject_index | `E` ‖ external_id | token | first insert of a subject |
| subject_index | `S` ‖ token(16) | external_id, created_tx, record and version counts | insert, correct |
| subject_index | `V` ‖ token ‖ record_id ‖ version_id | empty (one per version, so erasure lists versions without decrypting) | insert, correct |
| policy_state | `R` ‖ token ‖ record_id | retention_until (day), policy class | insert, retention set |
| policy_state | `H` ‖ token ‖ hold_id | scope, record_id, placed_at, released_at | hold place, hold release |
| policy_state | `Q` ‖ request_id | token, state, a timestamp per state, deadline, attempt, reason, recheck_day | erase request and every later step |
| policy_state | `X` ‖ token | request_id, state (the "blocked" marker read before every query and write) | erasure step 3 |
| audit_meta | `M` ‖ token | erased marker: request_id, erased_at, versions_erased | erasure step 5 |

Integers in keys are big-endian, so byte order is numeric order, and every subject-owned key starts with its prefix and then the token. One subject's data therefore sits in one contiguous key range per prefix, `[prefix ‖ token, prefix ‖ token ‖ 0xFF…)`, and that is what erasure deletes with `DeleteRange` and what cleanup compacts. The external ID appears only in the `E` key and the `S` value. Outside RocksDB, the subject's AES-256 key is one 32-byte file named by the token in hex in `--keys`, and the audit log is an append-only, hash-chained JSON-lines file in `--log`.

## 1. Insert

Create subject S000101 with one CGPA record, valid from 2027-01-01, kept until 2027-03-31.

```text
$ forgetlsm clock show
today 2027-01-01 (simulated)
$ forgetlsm insert --ext S000101 --valid-from 2027-01-01 --retention-until 2027-03-31 --payload '{"field":"cgpa","value":8.1}'
OK record_id 460482969600000000
$ forgetlsm describe S000101
S000101  token 3932e7c415ee7eb60d44b84eec9728d2
record 460482969600000000  retention_until 2027-03-31  policy_class 0
```

One `WriteBatch`: a new 128-bit token and key file; `E`‖"S000101" → token and the `S` entry; one `versions` entry, encrypted with AAD = token‖record_id‖version_id; one `V` entry; one `R` entry. The record_id is the first version's id: transaction time (µs since 1970) shifted left 8 bits, plus an ordinal.

## 2. Correct

On 2027-02-10 the CGPA turns out to have been 8.4 since 2027-02-01.

```text
$ forgetlsm clock advance --to 2027-02-10
OK today 2027-02-10
$ forgetlsm correct --ext S000101 --record 460482969600000000 --valid-from 2027-02-01 --payload '{"field":"cgpa","value":8.4}'
OK 2 new version(s): 461367705600000000 461367705600000001
```

Also one `WriteBatch` (spec section 4): the old version's value is rewritten with tx_end = now. It is never changed again after that (invariant I2). A left remainder (8.1 for [2027-01-01, 2027-02-01)) and the new version (8.4 from 2027-02-01) are written as new keys with fresh version_ids and nonces, plus their `V` entries and the new `S` counts. Nothing is overwritten in place: an LSM tree only appends, and older values disappear only when compaction drops them.

## 3. Read as of (bitemporal, known, valid, current)

What was believed about 2027-02-05 on 2027-02-01, and what is believed about it on 2027-02-11? Then the whole timeline as known on 2027-02-01, valid-time 2027-01-15 as believed now, and today's value.

```text
$ forgetlsm read --mode bitemporal --ext S000101 --record 460482969600000000 --v 2027-02-05 --k 2027-02-01
1 version(s)
version 460482969600000000  valid [2027-01-01, open)  tx [2027-01-01T00:00:00.000000Z, 2027-02-10T00:00:00.000000Z)  payload {"field":"cgpa","value":8.1}
$ forgetlsm read --mode bitemporal --ext S000101 --record 460482969600000000 --v 2027-02-05 --k 2027-02-11
1 version(s)
version 461367705600000001  valid [2027-02-01, open)  tx [2027-02-10T00:00:00.000000Z, open)  payload {"field":"cgpa","value":8.4}
$ forgetlsm read --mode known --ext S000101 --record 460482969600000000 --k 2027-02-01
1 version(s)
version 460482969600000000  valid [2027-01-01, open)  tx [2027-01-01T00:00:00.000000Z, 2027-02-10T00:00:00.000000Z)  payload {"field":"cgpa","value":8.1}
$ forgetlsm read --mode valid --ext S000101 --record 460482969600000000 --v 2027-01-15
version 461367705600000000  valid [2027-01-01, 2027-02-01)  tx [2027-02-10T00:00:00.000000Z, open)  payload {"field":"cgpa","value":8.1}
$ forgetlsm read --mode current --ext S000101 --record 460482969600000000
version 461367705600000001  valid [2027-02-01, open)  tx [2027-02-10T00:00:00.000000Z, open)  payload {"field":"cgpa","value":8.4}
```

A read is a prefix scan of `versions` from token‖record_id and a decrypt of each match; the engine filters on valid_start ≤ v < valid_end and tx_start ≤ k < tx_end. There is no secondary index on time, because the time intervals are in the value, not the key. Before every read the engine checks the `X` marker; after ACCESS_BLOCKED the answer is ERASED.

## 4. History

Every version of the record, closed ones included.

```text
$ forgetlsm read --mode history --ext S000101 --record 460482969600000000
3 version(s)
version 460482969600000000  valid [2027-01-01, open)  tx [2027-01-01T00:00:00.000000Z, 2027-02-10T00:00:00.000000Z)  payload {"field":"cgpa","value":8.1}
version 461367705600000000  valid [2027-01-01, 2027-02-01)  tx [2027-02-10T00:00:00.000000Z, open)  payload {"field":"cgpa","value":8.1}
version 461367705600000001  valid [2027-02-01, open)  tx [2027-02-10T00:00:00.000000Z, open)  payload {"field":"cgpa","value":8.4}
```

## 5. Retention

Extend the CGPA record's retention to 2027-04-30.

```text
$ forgetlsm retention set --ext S000101 --record 460482969600000000 --until 2027-04-30
OK
$ forgetlsm describe S000101
S000101  token 3932e7c415ee7eb60d44b84eec9728d2
record 460482969600000000  retention_until 2027-04-30  policy_class 0
```

A single put of the `R` entry (plus a RETENTION_CHANGED audit event). Erasure eligibility reads every `R` entry of the subject: retention is active while today < retention_until.

## 6. Hold

Place a SUBJECT hold (for example, a pending appeal).

```text
$ forgetlsm hold place --ext S000101 --scope SUBJECT
OK hold_id 1802217600000001
$ forgetlsm describe S000101
S000101  token 3932e7c415ee7eb60d44b84eec9728d2
record 460482969600000000  retention_until 2027-04-30  policy_class 0
hold 1802217600000001  SUBJECT  active
```

A put of `H`‖token‖hold_id. The hold_id is the commit's transaction time. Releasing it rewrites the value with released_at set, so the hold's history stays readable.

## 7. Erasure

Ask to erase S000101 on 2027-02-10. Both blockers are reported. Then release the hold, move the clock to 2027-05-01 (retention over) and look again. `--hold-cleanup` keeps the cleanup job paused in these invocations so step 8 can show the file check before and after it.

```text
$ forgetlsm erase request S000101
OK request_id 1802217600000002
$ forgetlsm erase status 1802217600000002
request 1802217600000002  state POSTPONED
token 3932e7c415ee7eb60d44b84eec9728d2
blocker RETENTION_ACTIVE on record 460482969600000000 (retention_until 2027-04-30)
blocker HOLD_ACTIVE SUBJECT hold 1802217600000001
requested_at 2027-02-10T00:00:00.000002Z
postponed_at 2027-02-10T00:00:00.000003Z
attempt 0
$ ls keys/
3932e7c415ee7eb60d44b84eec9728d2
$ forgetlsm hold release 1802217600000001
OK
$ forgetlsm --hold-cleanup clock advance --to 2027-05-01
OK today 2027-05-01
$ forgetlsm --hold-cleanup erase status 1802217600000002
request 1802217600000002  state CLEANUP_PENDING
token 3932e7c415ee7eb60d44b84eec9728d2
requested_at 2027-02-10T00:00:00.000002Z
postponed_at 2027-02-10T00:00:00.000003Z
authorized_at 2027-05-01T00:00:00.000000Z
blocked_at 2027-05-01T00:00:00.000001Z
key_removed_at 2027-05-01T00:00:00.000002Z
tombstoned_at 2027-05-01T00:00:00.000003Z
attempt 0
$ ls keys/
(empty)
$ forgetlsm --hold-cleanup read --mode current --ext S000101 --record 460482969600000000
NOT_FOUND: unknown subject
(exit 1)
$ forgetlsm --hold-cleanup token-status 3932e7c415ee7eb60d44b84eec9728d2
ERASED request 1802217600000002 state CLEANUP_PENDING erased_at 2027-05-01T00:00:00.000003Z versions_erased 3
```

What happened on disk, step by step (spec section 6):
- Step 1: a synchronous put of the `Q` entry (REQUESTED).
- Step 2: eligibility reads the `R` and `H` entries, and the `Q` value becomes POSTPONED with the blockers and recheck_day. The clock advance rechecks it and it becomes AUTHORIZED.
- Step 3: one synchronous batch writes `X`‖token and the new `Q` state. From here every read returns ERASED.
- Step 4: the key file is overwritten with zeros, fsynced and unlinked, and the directory is fsynced (the `ls keys/` lines). The ciphertext still in SST files can no longer be decrypted.
- Step 5: one synchronous batch of `DeleteRange` over the subject's `versions`, `V`, `R` and `H` ranges, deletes of `E` and `S`, and the `M` marker. "S000101" no longer resolves, so reads by external ID say NOT_FOUND, and only `token-status` (which reads `X` and `M`) still answers ERASED.

## 8. File check

```text
$ forgetlsm --hold-cleanup inspect-files 3932e7c415ee7eb60d44b84eec9728d2
SST_HITS  hits 1  files_scanned 1  entries_scanned 1  external_id not known to this process
$ forgetlsm erase status 1802217600000002
request 1802217600000002  state COMPLETED
token 3932e7c415ee7eb60d44b84eec9728d2
requested_at 2027-02-10T00:00:00.000002Z
postponed_at 2027-02-10T00:00:00.000003Z
authorized_at 2027-05-01T00:00:00.000000Z
blocked_at 2027-05-01T00:00:00.000001Z
key_removed_at 2027-05-01T00:00:00.000002Z
tombstoned_at 2027-05-01T00:00:00.000003Z
completed_at 2027-05-01T00:00:00.000004Z
attempt 0
$ forgetlsm --json log events --after-seq 12
{"message":"","ok":true,"result":{"events":[{"details":{"duration_us":285,"entries_scanned":0,"external_id_checked":false,"files_scanned":1,"hits":0},"event_type":"CLEANUP_COMPLETED","hash":"a3d55784b8815ebbe7223c54e221ad33cbc415cec0f2b6db99216e67509350e9","prev_hash":"0e2003d537018a085c7b700e4fb45fe2f6f0d0b87db768da59a661051ae25fb2","real_time":1795189468824015,"request_id":1802217600000002,"seq":13,"token":"3932e7c415ee7eb60d44b84eec9728d2"}]},"status":"OK","text":"1 event(s)"}
$ forgetlsm inspect-files 3932e7c415ee7eb60d44b84eec9728d2
PASS  hits 0  files_scanned 2  entries_scanned 0  external_id not known to this process
$ forgetlsm verify-log
OK (13 events, chain and checkpoint match)
```

A `DeleteRange` only writes a range tombstone: the old bytes stay in SST files and the WAL until compaction rewrites them. The file check opens every live SST file overlapping the subject's ranges with `SstFileReader` and scans the live WAL files for the 16-byte token. Any entry, deletion or tombstone endpoint in range counts as a hit. Before the cleanup job runs it finds hits. The job (configuration D: flush every column family, then `CompactRange` with `bottommost_level_compaction = kForce` over each range) removes them, its own check passes with 0 hits (the CLEANUP_COMPLETED event in `log events`; `external_id_checked` is false because the job ran in a new process after step 5, when the external ID is gone from disk, spec D22), and only then is the request COMPLETED. `inspect-files` after that point scans the files again, but this process no longer knows the external ID (spec D22), so it checks token-keyed data only and says so.

## How this differs from the SQL side

| | RocksDB (system of record) | PostgreSQL (results catalogue) |
|---|---|---|
| What it stores | the records themselves: subjects, versions, retention, holds, erasure requests | numbers about benchmark runs: experiments, configurations, environments, runs, erasure timelines, metrics |
| Data model | sorted byte keys in four column families; the engine defines the encoding (`src/engine/keys.cpp`, `value_codec.cpp`) | six relational tables with types (`analysis/schema.sql`) |
| Schema | none in the store; key prefixes (`E S V R H Q X M`) and fixed-width big-endian fields act as the schema | declared columns, primary keys, foreign keys, NOT NULL and CHECK constraints enforced by the server |
| Relationships | by key design: every subject key starts with its token, so "all of a subject's data" is one contiguous range per prefix | by foreign keys and joins (run → experiment, configuration, environment; timeline and metric → run) |
| Queries | point gets and prefix or range scans in key order; time conditions are checked in engine code after decrypting | declarative SQL: joins, GROUP BY, subqueries, window functions; the planner picks seq scans or indexes |
| Indexes | the key order is the only index; `V` entries are a hand-made secondary index (versions per subject without decrypting) | B-tree indexes chosen per query (docs/sql/queries.sql Q9) |
| Transactions | one `WriteBatch` per operation (atomic, one transaction time); subject locks and a commit mutex in the engine | ACID transactions with BEGIN, COMMIT, ROLLBACK and savepoints |
| Updates and deletes | append-only: a correction writes new keys and closes the old version; delete writes tombstones; space comes back only after compaction | UPDATE and DELETE change rows in place (MVCC under the hood); cascades follow foreign keys |
| Erasure | crypto-erasure (key file removed) plus range tombstones plus forced compaction plus a file check of SST and WAL files | not used for personal data; the catalogue holds only run statistics |
| Who uses it | the engine, the CLI, `serve`, the bridge, `fl_bench` | analysis only: `analysis/load_catalogue.py` loads fl_bench output; the engine never reads it |
