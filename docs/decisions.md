# Decisions log
## ADR-1 Pausing an erasure for the demo (2026-11-06, delegated by the team)
Problem: demo step 7 queries after ACCESS_BLOCKED but before the tombstone; step 8 shows the key file present then gone. Erasure steps normally run straight through.
Decision: add `erase request --stop-after block` (operation request_erasure gains optional stop_after) and `erase resume REQUEST_ID` (resume_erasure). stop_after is stored in the Q entry, so it survives restarts. Default none; benchmarks never set it. Evaluation demo step 7 reads: "ERASED for every query (before the tombstone); correction returns SUBJECT_ERASING; unchanged after restart". After the tombstone (steps 8-9) reads by external ID return NOT_FOUND and token-status returns ERASED. Add T21 for this option (pause survives restart; resume completes).
The plan doc (Design spec section 3 and 10, Evaluation T21 and demo steps 7-8) has been amended to match.
