-- Analysis views over the experiment catalogue (schema experiments, loaded by scripts/run_all.py; ADR-31).
--   PGOPTIONS='-c search_path=experiments' psql -d forgetlsm -f analysis/experiment_views.sql
-- Same rules as the Results screen (bridge/forgetlsm_bridge/experiments.py) and docs/evaluation.md:
-- a cell is one run_all cell (run_label E<k>_<cell>_r<n>); values are the median of the per-run
-- statistics with min-max; a run with fewer than half its requests completed is censored, and a
-- cell whose median run is censored reports '> T_max' instead of a number.

CREATE OR REPLACE VIEW run_cell AS
SELECT r.run_id, r.experiment_id, r.run_label,
       substring(r.run_label FROM '^E[1-6]_(.*)_r[0-9]+$') AS cell,
       c.name AS config, r.requests, r.completed, r.valid, r.tmax_s,
       (r.requests > 0 AND r.completed * 2 < r.requests) AS censored
FROM run r JOIN configuration c USING (configuration_id)
WHERE r.run_label ~ '^E[1-6]_';

CREATE OR REPLACE VIEW run_value AS
SELECT rc.*,
       max(m.value) FILTER (WHERE m."window" = 'all' AND m.op = '-' AND m.name = 'managed_file_latency_median_us_of_completed') AS managed_us,
       max(m.value) FILTER (WHERE m."window" = 'all' AND m.op = '-' AND m.name = 'access_removal_latency_median_us') AS access_us,
       max(m.value) FILTER (WHERE m."window" = 'all' AND m.op = '-' AND m.name = 'block_latency_median_us') AS block_us,
       max(m.value) FILTER (WHERE m."window" = 'all' AND m.op = '-' AND m.name = 'write_amplification') AS wa,
       max(m.value) FILTER (WHERE m."window" = 'all' AND m.op = 'read_current' AND m.name = 'p95_us') AS read_p95,
       max(m.value) FILTER (WHERE m."window" = 'all' AND m.op = 'correct' AND m.name = 'p95_us') AS correct_p95,
       max(m.value) FILTER (WHERE m."window" = 'baseline' AND m.op = 'read_current' AND m.name = 'p95_us') AS read_p95_before,
       max(m.value) FILTER (WHERE m."window" = 'burst' AND m.op = 'read_current' AND m.name = 'p95_us') AS read_p95_burst
FROM run_cell rc LEFT JOIN metric m ON m.run_id = rc.run_id
GROUP BY rc.run_id, rc.experiment_id, rc.run_label, rc.cell, rc.config, rc.requests, rc.completed, rc.valid, rc.tmax_s, rc.censored;

-- One row per experiment and cell.
CREATE OR REPLACE VIEW cell_summary AS
SELECT experiment_id, cell, config,
       count(*) AS runs,
       count(*) FILTER (WHERE valid) AS valid_runs,
       string_agg(completed || '/' || requests, ', ' ORDER BY run_label) AS completed_per_run,
       CASE WHEN max(requests) = 0 THEN 'no erasure'
            WHEN count(*) = 1 AND bool_and(censored) THEN '1 run, pending at the timeout'  -- ADR-33 item 3
            WHEN 2 * count(*) FILTER (WHERE censored) >= count(*) THEN '> T_max (' || round(max(tmax_s)) || ' s)'
            ELSE round((percentile_cont(0.5) WITHIN GROUP (ORDER BY managed_us) FILTER (WHERE NOT censored) / 1e3)::numeric, 1) || ' ms'
       END AS managed_file_median,
       round(percentile_cont(0.5) WITHIN GROUP (ORDER BY read_p95)::numeric, 1) AS read_current_p95_us,
       round(percentile_cont(0.5) WITHIN GROUP (ORDER BY correct_p95)::numeric, 1) AS correct_p95_us,
       round(percentile_cont(0.5) WITHIN GROUP (ORDER BY wa)::numeric, 2) AS write_amplification
FROM run_value
GROUP BY experiment_id, cell, config;

-- Overhead table (evaluation.md section 5): E1 runs of B, C, D divided by the median of A's runs.
CREATE OR REPLACE VIEW overhead_vs_a AS
WITH v AS (
  SELECT rv.config, x.metric, x.value
  FROM run_value rv
  JOIN LATERAL (VALUES ('read_current p95', rv.read_p95), ('correct p95', rv.correct_p95),
                       ('write amplification', rv.wa)) AS x(metric, value) ON true
  WHERE rv.experiment_id = 'E1'
), a AS (
  SELECT metric, percentile_cont(0.5) WITHIN GROUP (ORDER BY value) AS a_median FROM v WHERE config = 'A' GROUP BY metric
)
SELECT v.metric, v.config, round(a.a_median::numeric, 2) AS a_median,
       round((percentile_cont(0.5) WITHIN GROUP (ORDER BY v.value / a.a_median))::numeric, 3) AS ratio_median,
       round(min(v.value / a.a_median)::numeric, 3) AS ratio_min,
       round(max(v.value / a.a_median)::numeric, 3) AS ratio_max
FROM v JOIN a USING (metric)
GROUP BY v.metric, v.config, a.a_median;

-- Erasure table (evaluation.md section 5): E2 at 5% per configuration.
CREATE OR REPLACE VIEW erasure_by_config AS
SELECT config,
       string_agg(completed || '/' || requests, ', ' ORDER BY run_label) AS completed_per_run,
       round((percentile_cont(0.5) WITHIN GROUP (ORDER BY block_us) / 1e3)::numeric, 2) AS block_ms,
       round((percentile_cont(0.5) WITHIN GROUP (ORDER BY access_us) / 1e3)::numeric, 2) AS access_removal_ms,
       CASE WHEN count(*) = 1 AND bool_and(censored) THEN '1 run, pending at the timeout'  -- ADR-33 item 3
            WHEN 2 * count(*) FILTER (WHERE censored) >= count(*) THEN '> T_max (' || round(max(tmax_s)) || ' s)'
            ELSE round((percentile_cont(0.5) WITHIN GROUP (ORDER BY managed_us) FILTER (WHERE NOT censored) / 1e3)::numeric, 1) || ' ms'
       END AS managed_file_median,
       round(percentile_cont(0.5) WITHIN GROUP (ORDER BY wa)::numeric, 2) AS write_amplification,
       round(percentile_cont(0.5) WITHIN GROUP (ORDER BY read_p95_burst / NULLIF(read_p95_before, 0))::numeric, 2) AS read_p95_burst_over_before
FROM run_value
WHERE experiment_id = 'E2' AND cell ~ '_f5_'
GROUP BY config;
