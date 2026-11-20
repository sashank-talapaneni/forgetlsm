-- ForgetLSM results catalogue: twelve documented queries over the real pilot data.
-- Schema: analysis/schema.sql (six tables). Data: the four pilot runs fl_bench wrote, loaded with
--   psql -d forgetlsm -c 'DROP SCHEMA IF EXISTS pilot CASCADE'
--   python3 analysis/load_catalogue.py --schema pilot --init --experiment PILOT \
--       results/pilot/D_1000 results/pilot/D_10000 results/pilot/D_1000_before results/pilot/D_10000_before
-- Run all twelve and record the real outputs:  python3 scripts/sql_run.py queries  (-> docs/sql/outputs.txt)
-- Each "-- Qn." part runs in its own psql session with search_path = pilot.

-- Q1. Three-table join: which build and configuration produced each run, and how did its erasures end?
SELECT r.run_label,
       x.experiment_id,
       c.name                 AS config,
       c.cleanup,
       left(e.git_commit, 7)  AS commit,
       e.git_dirty,
       r.completed || ' / ' || r.requests AS erasures_completed
FROM run r
JOIN experiment    x USING (experiment_id)
JOIN configuration c USING (configuration_id)
JOIN environment   e USING (environment_id)
ORDER BY r.run_id;

-- Q2. GROUP BY with HAVING: final erasure states per run, keeping only states that cover at least 10% of a run's requests.
SELECT r.run_label, t.state, count(*) AS requests,
       round(100.0 * count(*) / r.requests, 1) AS pct_of_run
FROM erasure_timeline t
JOIN run r USING (run_id)
GROUP BY r.run_id, r.run_label, r.requests, t.state
HAVING count(*) >= 0.1 * r.requests
ORDER BY r.run_id, requests DESC;

-- Q3. Subquery: requests whose managed-file latency (authorized -> files clean) is above their own run's average.
SELECT r.run_label,
       count(*) AS slower_than_run_average,
       r.completed
FROM erasure_timeline t
JOIN run r USING (run_id)
WHERE t.t_clean - t.t_authorized > (SELECT avg(t2.t_clean - t2.t_authorized)
                                    FROM erasure_timeline t2
                                    WHERE t2.run_id = t.run_id AND t2.t_clean IS NOT NULL)
GROUP BY r.run_id, r.run_label, r.completed
ORDER BY r.run_id;

-- Q4. CTE: per-step durations, then the median (nearest rank, as the catalogue) of each step per run, in milliseconds.
WITH steps AS (
  SELECT run_id,
         (t_authorized  - t_request)     / 1e3 AS eligibility_ms,
         (t_blocked     - t_authorized)  / 1e3 AS block_ms,
         (t_key_removed - t_blocked)     / 1e3 AS key_ms,
         (t_tombstoned  - t_key_removed) / 1e3 AS tombstone_ms,
         (t_clean       - t_tombstoned)  / 1e3 AS cleanup_ms
  FROM erasure_timeline
  WHERE state = 'COMPLETED'
)
SELECT r.run_label,
       count(*) AS completed,
       round(percentile_disc(0.5) WITHIN GROUP (ORDER BY eligibility_ms), 1) AS eligibility_ms,
       round(percentile_disc(0.5) WITHIN GROUP (ORDER BY block_ms), 1) AS block_ms,
       round(percentile_disc(0.5) WITHIN GROUP (ORDER BY key_ms), 1) AS key_ms,
       round(percentile_disc(0.5) WITHIN GROUP (ORDER BY tombstone_ms), 1) AS tombstone_ms,
       round(percentile_disc(0.5) WITHIN GROUP (ORDER BY cleanup_ms), 1) AS cleanup_ms
FROM steps
JOIN run r USING (run_id)
GROUP BY r.run_id, r.run_label
ORDER BY r.run_id;

-- Q5. Window function (DENSE_RANK): the five slowest completed erasures of each 1,000-subject run.
SELECT run_label, seq, request_id, total_s, rnk
FROM (
  SELECT r.run_label, t.seq, t.request_id,
         round((t.t_clean - t.t_request) / 1e6, 3) AS total_s,
         dense_rank() OVER (PARTITION BY t.run_id ORDER BY t.t_clean - t.t_request DESC) AS rnk
  FROM erasure_timeline t
  JOIN run r USING (run_id)
  WHERE t.state = 'COMPLETED' AND r.run_label LIKE 'D\_1000%' AND r.run_label NOT LIKE 'D\_10000%'
) x
WHERE rnk <= 5
ORDER BY run_label, rnk;

-- Q6. Window function (LAG): how far apart did files become clean in D_1000? Running difference between consecutive t_clean, first 12.
SELECT seq,
       round(t_clean / 1e6, 3) AS clean_at_s,
       round((t_clean - lag(t_clean) OVER w) / 1e3, 1) AS since_previous_ms,
       row_number() OVER w AS nth_clean
FROM erasure_timeline
WHERE run_id = (SELECT run_id FROM run WHERE run_label = 'D_1000') AND t_clean IS NOT NULL
WINDOW w AS (ORDER BY t_clean)
ORDER BY t_clean
LIMIT 12;

-- Q7. Aggregate statistics from metric: foreground p95 latency per operation, baseline vs burst, averaged over runs (min-max range).
SELECT op,
       count(DISTINCT run_id)                                                  AS runs,
       round(avg(value) FILTER (WHERE "window" = 'baseline')::numeric, 1)      AS baseline_p95_us,
       round(avg(value) FILTER (WHERE "window" = 'burst')::numeric, 1)         AS burst_p95_us,
       min(value) FILTER (WHERE "window" = 'burst') || ' - ' ||
       max(value) FILTER (WHERE "window" = 'burst')                            AS burst_range_us,
       round((avg(value) FILTER (WHERE "window" = 'burst') /
              avg(value) FILTER (WHERE "window" = 'baseline'))::numeric, 2)    AS burst_over_baseline
FROM metric
WHERE name = 'p95_us' AND "window" IN ('baseline', 'burst')
GROUP BY op
ORDER BY op;

-- Q8. View: one row per run with the headline erasure and cost numbers, then a query over it.
CREATE OR REPLACE VIEW run_erasure_summary AS
SELECT r.run_label,
       c.name AS config,
       left(e.git_commit, 7) AS commit,
       r.requests,
       r.completed,
       max(m.value) FILTER (WHERE m.name = 'completion_fraction')                         AS completion_fraction,
       max(m.value) FILTER (WHERE m.name = 'managed_file_latency_median_us_of_completed') AS managed_median_us,
       round(max(m.value) FILTER (WHERE m.name = 'write_amplification')::numeric, 2)      AS write_amplification
FROM run r
JOIN configuration c USING (configuration_id)
JOIN environment   e USING (environment_id)
LEFT JOIN metric   m ON m.run_id = r.run_id AND m."window" = 'all' AND m.op = '-'
GROUP BY r.run_id, r.run_label, c.name, e.git_commit, r.requests, r.completed;

SELECT * FROM run_erasure_summary ORDER BY run_label;

-- Q9. Index and query plan: look up one erasure request by its id, before and after an index on request_id.
BEGIN;  -- the index is rolled back at the end, so every run of this file starts without it
ANALYZE erasure_timeline;
EXPLAIN (COSTS OFF) SELECT run_id, seq, state FROM erasure_timeline WHERE request_id = '1865116800000904';
CREATE INDEX idx_timeline_request_id ON erasure_timeline (request_id);
ANALYZE erasure_timeline;
EXPLAIN (COSTS OFF) SELECT run_id, seq, state FROM erasure_timeline WHERE request_id = '1865116800000904';
EXPLAIN (ANALYZE, COSTS OFF, TIMING OFF, SUMMARY OFF)
  SELECT run_id, seq, state FROM erasure_timeline WHERE request_id = '1865116800000904';
SELECT run_id, seq, state FROM erasure_timeline WHERE request_id = '1865116800000904';
ROLLBACK;

-- Q10. Transaction with a rollback: drop the two runs from before the ADR-23 fix, see the cascade, then undo it.
BEGIN;
SELECT count(*) AS runs, (SELECT count(*) FROM erasure_timeline) AS timeline_rows, (SELECT count(*) FROM metric) AS metric_rows FROM run;
DELETE FROM run WHERE run_label LIKE '%\_before' RETURNING run_id, run_label;
SELECT count(*) AS runs, (SELECT count(*) FROM erasure_timeline) AS timeline_rows, (SELECT count(*) FROM metric) AS metric_rows FROM run;
ROLLBACK;
SELECT count(*) AS runs, (SELECT count(*) FROM erasure_timeline) AS timeline_rows, (SELECT count(*) FROM metric) AS metric_rows FROM run;

-- Q11. Deliberate constraint violation: claim one more completed erasure than fl_bench measured (completed + censored must equal requests).
UPDATE run SET completed = completed + 1 WHERE run_label = 'D_10000_before';
SELECT run_label, requests, completed, censored FROM run WHERE run_label = 'D_10000_before';

-- Q12. CTE + self-join: what the ADR-23 fix changed, per subject count (after vs before: completion and write amplification).
WITH s AS (
  SELECT r.run_label,
         regexp_replace(r.run_label, '_before$', '') AS size_label,
         r.run_label LIKE '%\_before' AS before_fix,
         r.completed, r.requests,
         m.value AS write_amplification
  FROM run r
  JOIN metric m ON m.run_id = r.run_id AND m."window" = 'all' AND m.op = '-' AND m.name = 'write_amplification'
)
SELECT a.size_label,
       b.completed || '/' || b.requests AS completed_before,
       a.completed || '/' || a.requests AS completed_after,
       round(b.write_amplification::numeric, 2) AS wa_before,
       round(a.write_amplification::numeric, 2) AS wa_after,
       round((100 * (a.write_amplification / b.write_amplification - 1))::numeric, 1) AS wa_change_pct
FROM s a
JOIN s b ON b.size_label = a.size_label AND b.before_fix AND NOT a.before_fix
ORDER BY a.size_label;
