# Trace format (JSON lines)

Traces drive `fl_bench --trace FILE --config A|B|C|D --out DIR` and the test-suite replayer (T15). Source: spec §10 (line fields), spec §3 (operations), spec §11 (synthetic data), docs/decisions.md ADR-3 (argument encoding). The generator is `scripts/gen_traces.py` (phase P6b).

## File layout

- UTF-8, one JSON object per line, no blank lines.
- Line 1 is the header. Every later line is one operation.

```json
{"trace_header": {"version": 1, "seed": 42}}
```

| Header field | Type | Meaning |
|---|---|---|
| version | int | Format version, currently 1 |
| seed | uint64 | Seed for payload filler (and recorded in the run's environment manifest, spec §11) |

Readers ignore extra header fields, such as generator parameters.

## Operation lines

| Field | Type | Meaning |
|---|---|---|
| seq | uint64 | Starts at 1 and goes up by 1 per line across the whole file |
| phase | string | `load`, `warmup` or `measure` (Evaluation §3, §4) |
| thread | int ≥ 0 | Replaying thread. Each thread replays its own lines in seq order, closed loop |
| op | string | Operation name from spec §3 (table below) |
| args | object | Operation inputs (below). Unknown keys are an error |

Phases run in order: all `load` lines, then `warmup`, then `measure`.

### Argument conventions (ADR-3)

- **Days** (`valid_from`, `valid_to`, `retention_until`, `v`): ISO dates `"YYYY-MM-DD"` in UTC. The replayer converts them to int32 days since 1970-01-01 (D2). An open `valid_to` is `null` or omitted (open end = INT32_MAX).
- **Transaction time** (`k`): int64 microseconds since the epoch (D3). With the simulated clock, a day starts at `days × 86,400,000,000` (D12).
- **Engine-assigned ids** are referenced by the `seq` of the line that created them:
  `record_ref` → an `insert_record` line; `hold_ref` → a `place_hold` line; `request_ref` → a `request_erasure` line; `subject_ref` → the `insert_record` line that created the subject (for operations that take a token). A ref must point to an earlier line in the same thread or in an earlier phase.
- **External IDs**: 1–64 bytes, synthetic only (`S000001`, spec §11; ADR-2).
- **Payloads**: `payload` is a small JSON object and `payload_size` (default 256) is the padded length in bytes. The replayer pads with filler from a PRNG seeded by (header seed, seq), so a replay is byte-identical. `canary: true` puts the 32-byte test canary at the start of the payload (spec §7, §11). The filler algorithm and canary string are fixed in P6b.
- **policy_class**: 0 = education, 1 = healthcare.

## Operations (spec §3), one example each

`insert_record`: external_id, valid_from, retention_until, policy_class, payload, payload_size, optional canary
```json
{"seq": 1, "phase": "load", "thread": 0, "op": "insert_record", "args": {"external_id": "S000001", "valid_from": "2027-01-01", "retention_until": "2027-06-30", "policy_class": 0, "payload": {"field": "cgpa", "value": 9.2}, "payload_size": 256}}
```

`correct`: external_id, record_ref, valid_from, optional valid_to, payload, payload_size
```json
{"seq": 2, "phase": "load", "thread": 0, "op": "correct", "args": {"external_id": "S000001", "record_ref": 1, "valid_from": "2027-03-01", "valid_to": null, "payload": {"field": "cgpa", "value": 9.5}, "payload_size": 256}}
```

`read_current`: external_id, record_ref
```json
{"seq": 3, "phase": "measure", "thread": 0, "op": "read_current", "args": {"external_id": "S000001", "record_ref": 1}}
```

`read_valid_at`: external_id, record_ref, v
```json
{"seq": 4, "phase": "measure", "thread": 0, "op": "read_valid_at", "args": {"external_id": "S000001", "record_ref": 1, "v": "2027-03-05"}}
```

`read_known_at`: external_id, record_ref, k
```json
{"seq": 5, "phase": "measure", "thread": 0, "op": "read_known_at", "args": {"external_id": "S000001", "record_ref": 1, "k": 1804636800000000}}
```

`read_bitemporal`: external_id, record_ref, v, k
```json
{"seq": 6, "phase": "measure", "thread": 0, "op": "read_bitemporal", "args": {"external_id": "S000001", "record_ref": 1, "v": "2027-03-05", "k": 1804291200000000}}
```

`history`: external_id, record_ref
```json
{"seq": 7, "phase": "measure", "thread": 0, "op": "history", "args": {"external_id": "S000001", "record_ref": 1}}
```

`set_retention`: external_id, record_ref, retention_until
```json
{"seq": 8, "phase": "measure", "thread": 0, "op": "set_retention", "args": {"external_id": "S000001", "record_ref": 1, "retention_until": "2027-05-31"}}
```

`place_hold`: external_id, scope (`SUBJECT` or `RECORD`), record_ref (RECORD only)
```json
{"seq": 9, "phase": "measure", "thread": 0, "op": "place_hold", "args": {"external_id": "S000001", "scope": "RECORD", "record_ref": 1}}
```

`release_hold`: hold_ref
```json
{"seq": 10, "phase": "measure", "thread": 0, "op": "release_hold", "args": {"hold_ref": 9}}
```

`request_erasure`: external_id, optional stop_after (`"block"`; demo and T21 only. Benchmark traces never set it, ADR-1)
```json
{"seq": 11, "phase": "measure", "thread": 0, "op": "request_erasure", "args": {"external_id": "S000001"}}
```

`resume_erasure`: request_ref (only after a request with stop_after; never in benchmark traces, ADR-1)
```json
{"seq": 12, "phase": "measure", "thread": 0, "op": "resume_erasure", "args": {"request_ref": 11}}
```

`cancel_erasure`: request_ref
```json
{"seq": 13, "phase": "measure", "thread": 0, "op": "cancel_erasure", "args": {"request_ref": 11}}
```

`erasure_status`: request_ref
```json
{"seq": 14, "phase": "measure", "thread": 0, "op": "erasure_status", "args": {"request_ref": 11}}
```

`status_by_token`: subject_ref
```json
{"seq": 15, "phase": "measure", "thread": 0, "op": "status_by_token", "args": {"subject_ref": 1}}
```

`verify_log`: no arguments
```json
{"seq": 16, "phase": "measure", "thread": 0, "op": "verify_log", "args": {}}
```

`inspect_files`: subject_ref
```json
{"seq": 17, "phase": "measure", "thread": 0, "op": "inspect_files", "args": {"subject_ref": 1}}
```

`advance_clock`: days (int ≥ 1; simulated clock only)
```json
{"seq": 18, "phase": "measure", "thread": 0, "op": "advance_clock", "args": {"days": 1}}
```

The `k` values above are midnight UTC of 2027-03-10 (1804636800000000) and of 2027-03-06 (1804291200000000).
