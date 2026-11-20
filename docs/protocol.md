# serve protocol (P7a, ADR-19)

`forgetlsm --db DIR --keys DIR --log DIR [--clock real|sim] [--encrypt on|off] [--cleanup background|prioritized] serve`

The process opens the store once, then reads **one JSON object per line** on stdin and writes **one JSON line** per request on stdout, in order. EOF on stdin closes the store and exits 0. Requests run one at a time. The FastAPI bridge (P8) is the only intended client; the CLI runs the same executor (`src/cli/commands.cpp`), so `text` is exactly what the CLI prints.

In serve the file-check poller runs once per second (A, B). With `--clock real`, the recheck timer also polls once per second.

## Request

```json
{"id": 7, "op": "read_bitemporal", "external_id": "S000001", "record_id": "460482969600000000", "v": "2027-03-05", "k": "2027-03-06"}
```

| Field | Meaning |
|---|---|
| op | Operation name (table below). Required |
| id | Any JSON value; echoed back unchanged. Optional |
| wait | Default true: after the operation, wait until the erasure worker and the cleanup scheduler are idle (as the CLI does). false = answer at once |
| other fields | The operation's arguments |

Argument types:
- Dates are `"YYYY-MM-DD"`.
- `k` is microseconds since the epoch (number or string), or a date, meaning its midnight UTC.
- Ids (`record_id`, `hold_id`, `request_id`) are decimal strings or numbers.
- `token` is 32 hex characters.
- `payload` is a string, stored as given.

## Response

```json
{"id": 7, "ok": true, "status": "OK", "message": "", "result": {...}, "text": "1 version(s)\nversion ..."}
```

`status` is one of:
- `OK`, `NOT_FOUND`, `ERASED`, `SUBJECT_ERASING`, `INVALID_INTERVAL`, `TOO_MANY_VERSIONS`, `NOT_CANCELLABLE`, `ERROR` (spec section 3);
- `USAGE`: a malformed line, an unknown op, or a bad or missing argument. `message` says which.

`result` is null unless `ok`, except for `verify_log`, which returns its report with status `ERROR` when the log fails verification.

**64-bit ids (record_id, version_id, hold_id, request_id) are JSON strings**, because they exceed 2^53. Transaction times (below 2^53) are numbers. An open valid end or transaction end is `null`.

## Operations

| op | Arguments | result |
|---|---|---|
| insert_record | external_id, valid_from, retention_until, payload, policy_class (0/1, default 0) | record_id |
| correct | external_id, record_id, valid_from, valid_to (optional), payload | version_ids [] |
| read_current | external_id, record_id | versions [1] |
| read_valid_at | external_id, record_id, v | versions [1] |
| read_known_at | external_id, record_id, k | versions [] |
| read_bitemporal | external_id, record_id, v, k | versions [] |
| history | external_id, record_id | versions [] |
| set_retention | external_id, record_id, retention_until | {} |
| place_hold | external_id, scope (SUBJECT/RECORD), record_id (RECORD only) | hold_id |
| release_hold | hold_id | {} |
| request_erasure | external_id, stop_after ("block", optional) | request_id |
| resume_erasure, cancel_erasure | request_id | {} |
| erasure_status | request_id | status object (below) |
| list_requests | none | requests [status object] |
| status_by_token | token | status ACTIVE/ERASED, request_id, state, erased_at, versions_erased |
| verify_log | none | outcome, ok, events, seq (first bad), detail |
| inspect_files | token | outcome, passed, files_scanned, entries_scanned, hits, external_id_checked, duration_us, detail |
| advance_clock | days or to (a date after today); `--clock sim` only | today |
| clock_now | none | today, simulated |
| describe_subject | external_id | external_id, token, records [{record_id, retention_until, policy_class}], holds [{hold_id, scope, record_id, placed_at, released_at, active}] |
| audit_events | after_seq (default 0), limit (default 1000) | events: the log's JSON lines, in order. A line that does not parse is returned as {line, raw, malformed: true} |
| statistics | none | Store::StatisticsJson (ADR-18) |
| cleanup_pause | paused (default true) | paused. While paused, cleanup jobs queue but do not start (demo step 9) |

A version is {record_id, version_id, valid_start, valid_end, tx_start, tx_end, payload}.

The erasure status object has these fields:
- request_id, token, state, paused, stop_after_block, needs_attention, attempt;
- recheck_day, blockers [{reason RETENTION_ACTIVE, record_id, retention_until} or {reason HOLD_ACTIVE, hold_id, scope, record_id}];
- timestamps {requested_at, postponed_at, authorized_at, blocked_at, key_removed_at, tombstoned_at, completed_at, cancelled_at}: transaction times, or null;
- key_removal_skipped, deadline_real_us, last_error;
- latency_us {authorized_to_blocked, blocked_to_key_removed, authorized_to_key_removed, tombstoned_to_clean, authorized_to_clean}: steady_clock microseconds, measured in this process only (null when a step ran in another process).

## CLI mapping

Global option `--cleanup-deadline-s N` (1..86400, default 5): D_cleanup for requests authorized by that process (spec D13, ADR-30).

| CLI | op |
|---|---|
| `insert --ext ID --valid-from D --retention-until D --payload TEXT [--policy-class N]` | insert_record |
| `correct --ext ID --record RID --valid-from D [--valid-to D] --payload TEXT` | correct |
| `read --mode current\|valid\|known\|bitemporal\|history --ext ID --record RID [--v D] [--k K]` | read_* / history |
| `retention set --ext ID --record RID --until D` | set_retention |
| `hold place --ext ID --scope S [--record RID]`, `hold release HOLD_ID` | place_hold, release_hold |
| `erase request ID [--stop-after block]`, `erase resume\|status\|cancel REQUEST_ID`, `erase list` | request/resume/status/cancel, list_requests |
| `token-status TOKEN`, `verify-log`, `inspect-files TOKEN` | status_by_token, verify_log, inspect_files |
| `clock advance --days N\|--to D`, `clock show` | advance_clock, clock_now |
| `describe ID`, `log events [--after-seq N] [--limit N]`, `stats` | describe_subject, audit_events, statistics |

`--json` prints the response object (without `id`) instead of `text`.

Exit status: 0 for OK, 1 for any other engine status (including a failed verify-log), 2 for usage or setup errors.

Each CLI invocation is a full open and close of the store, and it waits for the erasure worker to be idle both before and after the operation. `--hold-cleanup` opens with the cleanup scheduler paused.

With `--clock sim`, the simulated day is stored in `<log>/sim_clock`, starting at `--sim-start` (default 2027-01-01).

## Bridge HTTP API (P8a, ADR-24)

Start: `bridge/.venv/bin/python -m forgetlsm_bridge [--port 8765] [--workdir bridge/work] [--keep]` (from `bridge/`). It runs `forgetlsm --cleanup-deadline-s 120 session` (config D, simulated clock; the 120 s cleanup deadline keeps a live demo's pauses from logging DEADLINE_MISSED, ADR-30) and relays commands. Every engine reply has the form `{"command", "rc", "ok", "status", "message", "text", "result"}`, where `command` is the CLI line as typed and `text` is exactly what the CLI prints.

| Method and path | Body or query | Answer |
|---|---|---|
| GET /api/state | | engine config (A-D), today, erasure requests, demo progress, last audit seq |
| GET /api/query | `ext` | `{"subject": describe reply, "records": [{"record", "history": reply}]}` |
| GET /api/query | `ext, record, mode[, v][, k]` | one read reply; v for valid/bitemporal, k (date or µs) for known/bitemporal |
| POST /api/erasure | `{"ext", "stop_after_block": bool}` | `{"request": reply, "status": reply}` |
| GET /api/erasure/{id} | | status reply |
| DELETE /api/erasure/{id} | | cancel reply |
| POST /api/verify | | `{"verify": reply, "events": [audit events]}` |
| POST /api/demo/{n} | n = 1..10 in order; 0 restarts | `{"step", "title", "lines", "commands", "next"}`; step 10 adds `transcript` |
| WS /api/events | | `hello`, then `command` (each reply) and `audit` (each new event) messages |
| GET /api/results/{E1..E6, PILOT} | | `{"experiment", "measured": true, "runs": [{"run", "summary", "files"}]}` |

Errors: 400 `{"error": {"code": "INVALID_INPUT", "field", "message"}}`; 404 `NO_RESULTS`; 409 `DEMO_ORDER`; 503 `ENGINE_UNAVAILABLE`. Engine statuses such as NOT_FOUND or ERASED are 200 replies with `ok: false`.

### Endpoints added in Prompt 18 (ADR-27)

Each wraps one `forgetlsm session` command and answers its reply (same shape as above). The bridge checks inputs first and answers 400 with the field it names; the engine still checks everything itself.

| Method and path | Body or query | Session command | Answer |
|---|---|---|---|
| POST /api/records | `{"ext", "valid_from", "retention_until", "policy_class"?: 0\|1, "payload"}` | `insert --ext --valid-from --retention-until --policy-class --payload` | reply; `result.record_id` |
| POST /api/records/{record_id}/correct | `{"ext", "valid_from", "valid_to"?, "payload"}` | `correct --ext --record --valid-from [--valid-to] --payload` | reply; `result.version_ids` |
| PUT /api/records/{record_id}/retention | `{"ext", "retention_until"}` | `retention set --ext --record --retention-until` | reply |
| POST /api/holds | `{"ext", "scope": "SUBJECT"\|"RECORD", "record_id"?}` | `hold place --ext --scope [--record]` | reply; `result.hold_id` |
| DELETE /api/holds/{hold_id} | | `hold release HOLD_ID` | reply |
| POST /api/erasure/{id}/resume | | `erase resume ID` | reply |
| GET /api/token/{token} | | `token-status TOKEN` | reply; after the tombstone `result` has the erased marker: `status`, `request_id`, `state`, `erased_at`, `versions_erased` |
| GET /api/audit | `after_seq`? | `log events [--after-seq]` | `{"events": [...], "command"}` |
| POST /api/verify/tamper | `{"seq"?}` (default: the middle event) | `verify-log`, twice, in a separate one-shot process on a temporary copy | `{"copy", "events", "seq", "change", "before": reply, "after": reply, "real_log_sha256": {"before", "after"}}` |

Input rules: dates are YYYY-MM-DD with a year from 1970. `valid_to` is optional and must be after `valid_from`, because `[valid_from, valid_to)` excludes its end and would otherwise be empty. The payload is a JSON object of at most 4096 characters. A RECORD hold needs `record_id`, and a SUBJECT hold takes none. A token is 32 hexadecimal characters.

Tamper demo: the bridge pauses commands and copies `checkpoint/checkpoint`, then `log/audit.jsonl` and `sim_clock`, into a new temporary folder. It runs `forgetlsm --db TMP/db --keys TMP/keys --log TMP/log --clock sim verify-log` on the copy, changes the first digit of `real_time` in event `seq` of the copy, and verifies again. It then deletes the folder. The real log is only read; `real_log_sha256` shows it is unchanged. Both verify replies are also sent on WS /api/events as `command` messages with `"tamper": true`. Errors: 409 `NO_EVENTS` (empty log), 409 `CANNOT_EDIT`, 409 `LOG_BUSY`, 400 `seq`.

Subjects: there is no GET /api/subjects. The session has no command that lists or counts subjects, so the endpoint would need a new engine operation (frozen; ADR-27 item 2).

### Endpoints added in Prompt 19 (ADR-28)

| Method and path | Body or query | Answer |
|---|---|---|
| GET /api/results/{E1..E6, PILOT} | | as above; each run also has `label`: `{"config", "seed", "subjects", "commit", "dirty", "encrypt", "cleanup"}` and `written_at` (summary.json time, UTC) |
| GET /api/results/{E1..E6, PILOT}/{run} | `run` = the fl_bench `--out` directory name | `{"experiment", "run", "measured": true, "label", "summary", "environment", "timeline": [erasure_timeline.csv rows, µs since replay start], "latency": [{"op", "count", "p50", "p95", "p99", "max"}], "write": {"logical_bytes", "flush_bytes", "compaction_write_bytes", "compaction_read_bytes", "wal_bytes", "write_amplification"}, "lsm": {"deepest_level", "column_families": {name: {"files_per_level", "live_sst_bytes", "estimate_num_keys"}}}, "cleanup"}` |

Read-only; reads only the five files fl_bench wrote in `results/<experiment>/<run>/`. Latency percentiles are nearest rank over the measured phase (`start_us >= phase_start_us.measure`), and write amplification is `(flush + compaction write + WAL bytes) / logical bytes`, both exactly as `analysis/load_catalogue.py` (tested against it). `subjects` comes from the header of the trace the run replayed (the manifest's `trace_file`, or a file of the same name next to the run directory) and is `null` when that trace is gone. Errors: 400 `run` (not a plain directory name), 404 `NO_RESULTS` (directory or one of the five files missing).

### Endpoints added in Prompt 20 (ADR-31)

`GET /api/results/{experiment}/cells` (E1 to E6; 400 for PILOT or an unknown name, 404 NO_RESULTS when `results/<E>/` has no run): the experiment's cells, built from the runs `scripts/run_all.py` links into `results/<E>/` as `<E>_<cell>_r<n>`. Answer: `{"experiment", "measured": true, "cells": [...], "skipped": [names that are not cell runs]}`. Each cell has:
- `params` (config, subjects, versions, erasure_pct, deadline_s, budget, coalesce), `label` (config, seed, subjects, commit, dirty, encrypt, cleanup), `commits`, `valid_runs`;
- `runs`: per run `run`, `name`, `valid`, `requests`, `completed`, `censored`, `tmax_s`, `managed_median_us`, `write_amplification`, `replay_s`;
- `agg`: per statistic `{median, min, max, over_tmax, runs, runs_over_tmax}`. The statistics are `managed_median_us`, `access_median_us`, `block_median_us`, `completion_fraction`, `deadline_missed`, `write_amplification`, `replay_s`, and `<window>.<op>.<p50|p95|p99>` for the windows all, baseline, burst and after and the ops read_current, read_valid_at, read_known_at, read_bitemporal and correct;
- `series`: per one-second window around the first erasure request (-20 s to +60 s), the median over runs of the read_current and correct p95.

Censoring: a run with fewer than half its requests completed has `censored: true` and `managed_median_us: null`. A cell whose median run is censored has `over_tmax: true` and `median: null`; the screen shows "> T_max", never a number. The run list and run detail endpoints also read `results/E1` … `results/E6` (upper case, as run_all writes them) as well as `results/pilot`.
