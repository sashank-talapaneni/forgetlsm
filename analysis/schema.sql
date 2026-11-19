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
