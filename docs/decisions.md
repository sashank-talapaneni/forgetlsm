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
