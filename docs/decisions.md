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
