-- ForgetLSM results catalogue (overview C13, ADR-22). PostgreSQL only; never used by the
-- engine. RocksDB stays the system of record; these tables are loaded from the files
-- fl_bench writes (manifest.json, summary.json, statistics.json, erasure_timeline.csv,
-- latency.csv) by analysis/load_catalogue.py. Idempotent: safe to run again.

CREATE TABLE IF NOT EXISTS experiment (
  experiment_id  text PRIMARY KEY,          -- E1 .. E6, or PILOT
  question       text NOT NULL,
  varies         text NOT NULL,
  measures       text NOT NULL,
  configs        text NOT NULL             -- e.g. 'A-D'
);

CREATE TABLE IF NOT EXISTS configuration (
  configuration_id   serial PRIMARY KEY,
  name               char(1) NOT NULL CHECK (name IN ('A', 'B', 'C', 'D')),
  encrypt            boolean NOT NULL,
  cleanup            text NOT NULL CHECK (cleanup IN ('background', 'prioritized')),
  cleanup_budget     integer NOT NULL,
  coalesce           boolean NOT NULL,
  cleanup_deadline_s double precision NOT NULL,
  filecheck_poll_ms  integer NOT NULL,
  UNIQUE (name, cleanup_budget, coalesce, cleanup_deadline_s, filecheck_poll_ms)
);

CREATE TABLE IF NOT EXISTS environment (
  environment_id     serial PRIMARY KEY,
  fingerprint        text NOT NULL UNIQUE,  -- SHA-256 of the manifest fields below
  cpu_model          text NOT NULL,
  cpu_cores_online   integer NOT NULL,
  cgroup_cpu_max     text NOT NULL,
  ram                text NOT NULL,
  disk_model         text NOT NULL,
  os                 text NOT NULL,
  kernel             text NOT NULL,
  compiler           text NOT NULL,
  build_type         text NOT NULL,
  cxx_flags          text NOT NULL,
  rocksdb_version    text NOT NULL,
  openssl_version    text NOT NULL,
  forgetlsm_version  text NOT NULL,
  git_commit         text NOT NULL,
  git_dirty          boolean NOT NULL,
  pinned_rocksdb_options jsonb NOT NULL
);

CREATE TABLE IF NOT EXISTS run (
  run_id             serial PRIMARY KEY,
  run_label          text NOT NULL UNIQUE,  -- the fl_bench --out directory name
  experiment_id      text REFERENCES experiment (experiment_id),
  configuration_id   integer NOT NULL REFERENCES configuration (configuration_id),
  environment_id     integer NOT NULL REFERENCES environment (environment_id),
  trace_file         text NOT NULL,
  trace_sha256       text NOT NULL,
  seed               numeric(20, 0) NOT NULL,
  threads            integer NOT NULL,
  start_day          date NOT NULL,
  tmax_s             double precision NOT NULL,
  page_cache_dropped boolean NOT NULL,
  operations         bigint NOT NULL,
  unexpected_statuses bigint NOT NULL,
  valid              boolean NOT NULL,
  requests           integer NOT NULL,
  completed          integer NOT NULL,
  censored           integer NOT NULL,
  replay_s           double precision NOT NULL,
  load_flush_compact_s double precision NOT NULL,
  observe_s          double precision NOT NULL,
  verify_log         text NOT NULL,
  deepest_level_with_files integer NOT NULL,
  loaded_at          timestamptz NOT NULL DEFAULT now()
);

-- One row per request_erasure line; times are microseconds since the replay origin.
CREATE TABLE IF NOT EXISTS erasure_timeline (
  run_id         integer NOT NULL REFERENCES run (run_id) ON DELETE CASCADE,
  seq            bigint NOT NULL,
  request_id     text NOT NULL,            -- 64-bit id as text (ADR-19 item 7)
  state          text NOT NULL,
  t_request      bigint,
  t_authorized   bigint,
  t_blocked      bigint,
  t_key_removed  bigint,                   -- null in A and C (no key, D19)
  t_tombstoned   bigint,
  t_clean        bigint,
  censored       boolean NOT NULL,
  PRIMARY KEY (run_id, seq)
);

-- Derived per-run metrics (evaluation section 5). window: all, baseline, burst or after;
-- op: an operation name, or '-' for run-level metrics.
CREATE TABLE IF NOT EXISTS metric (
  run_id   integer NOT NULL REFERENCES run (run_id) ON DELETE CASCADE,
  "window" text NOT NULL CHECK ("window" IN ('all', 'baseline', 'burst', 'after')),
  op       text NOT NULL,
  name     text NOT NULL,
  value    double precision,
  unit     text NOT NULL,
  PRIMARY KEY (run_id, "window", op, name)
);

-- Constraints added in Prompt 19b (ADR-29). Named, and added only when missing, so this file
-- still runs on a catalogue created before them (CREATE TABLE IF NOT EXISTS keeps old tables).
-- Every rule restates something fl_bench or the spec already guarantees; the loader's rows
-- satisfy all of them.
DO $$
DECLARE
  c record;
BEGIN
  FOR c IN SELECT * FROM (VALUES
    -- experiment: E1..E6 (evaluation section 4) or the pilot
    ('experiment', 'experiment_id_known', 'CHECK (experiment_id ~ ''^(E[1-6]|PILOT)$'')'),
    -- configuration: the letter fixes encryption and cleanup mode (CLAUDE.md configs A-D)
    ('configuration', 'configuration_letter_encrypt', 'CHECK (encrypt = (name IN (''B'', ''D'')))'),
    ('configuration', 'configuration_letter_cleanup', 'CHECK ((cleanup = ''prioritized'') = (name IN (''C'', ''D'')))'),
    ('configuration', 'configuration_budget_positive', 'CHECK (cleanup_budget >= 1)'),
    ('configuration', 'configuration_deadline_positive', 'CHECK (cleanup_deadline_s > 0)'),
    ('configuration', 'configuration_poll_positive', 'CHECK (filecheck_poll_ms > 0)'),
    -- environment: hashes have their full hex length
    ('environment', 'environment_fingerprint_hex', 'CHECK (fingerprint ~ ''^[0-9a-f]{64}$'')'),
    ('environment', 'environment_commit_hex', 'CHECK (git_commit ~ ''^[0-9a-f]{40}$'')'),
    ('environment', 'environment_cores_positive', 'CHECK (cpu_cores_online > 0)'),
    -- run: counts are consistent (fl_bench writes censored = requests - completed)
    ('run', 'run_trace_sha256_hex', 'CHECK (trace_sha256 ~ ''^[0-9a-f]{64}$'')'),
    ('run', 'run_threads_positive', 'CHECK (threads > 0)'),
    ('run', 'run_counts_nonnegative', 'CHECK (operations >= 0 AND unexpected_statuses >= 0 AND requests >= 0 AND completed >= 0 AND censored >= 0)'),
    ('run', 'run_completed_plus_censored', 'CHECK (completed + censored = requests)'),
    ('run', 'run_times_nonnegative', 'CHECK (replay_s >= 0 AND load_flush_compact_s >= 0 AND observe_s >= 0 AND tmax_s > 0)'),
    ('run', 'run_deepest_level_range', 'CHECK (deepest_level_with_files BETWEEN -1 AND 6)'),
    -- erasure_timeline: known states, ids are 64-bit numbers as text, steps happen in order
    ('erasure_timeline', 'timeline_state_known', 'CHECK (state IN (''REQUESTED'', ''POSTPONED'', ''AUTHORIZED'', ''ACCESS_BLOCKED'', ''KEY_REMOVED'', ''CLEANUP_PENDING'', ''COMPLETED'', ''CANCELLED'', ''FAILED''))'),
    ('erasure_timeline', 'timeline_request_id_digits', 'CHECK (request_id ~ ''^[0-9]{1,20}$'')'),
    ('erasure_timeline', 'timeline_censored_iff_not_completed', 'CHECK (censored = (state <> ''COMPLETED''))'),
    ('erasure_timeline', 'timeline_times_nonnegative', 'CHECK (t_request >= 0)'),
    ('erasure_timeline', 'timeline_steps_in_order', 'CHECK ((t_authorized IS NULL OR t_authorized >= t_request) AND (t_blocked IS NULL OR t_blocked >= t_authorized) AND (t_key_removed IS NULL OR t_key_removed >= t_blocked) AND (t_tombstoned IS NULL OR t_tombstoned >= coalesce(t_key_removed, t_blocked)) AND (t_clean IS NULL OR t_clean >= t_tombstoned))'),
    ('erasure_timeline', 'timeline_completed_has_clean', 'CHECK (state <> ''COMPLETED'' OR t_clean IS NOT NULL)'),
    ('erasure_timeline', 'timeline_request_once_per_run', 'UNIQUE (run_id, request_id)'),
    -- metric: the units the loader writes; no negative measurements
    ('metric', 'metric_unit_known', 'CHECK (unit IN (''ops'', ''us'', ''bytes'', ''ratio'', ''requests/s''))'),
    ('metric', 'metric_value_nonnegative', 'CHECK (value IS NULL OR value >= 0)'),
    ('metric', 'metric_op_present', 'CHECK (length(op) > 0 AND length(name) > 0)')
  ) AS v(tbl, name, def)
  LOOP
    IF NOT EXISTS (SELECT 1 FROM pg_constraint k JOIN pg_class t ON t.oid = k.conrelid
                   WHERE k.conname = c.name AND t.relname = c.tbl
                     AND t.relnamespace = to_regnamespace(current_schema())) THEN
      EXECUTE format('ALTER TABLE %I ADD CONSTRAINT %I %s', c.tbl, c.name, c.def);
    END IF;
  END LOOP;
END $$;
