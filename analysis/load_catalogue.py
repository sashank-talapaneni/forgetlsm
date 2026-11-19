#!/usr/bin/env python3
"""Load fl_bench run directories into the PostgreSQL results catalogue (C13, ADR-22).

  analysis/load_catalogue.py [--db forgetlsm] [--schema public] [--experiment E1]
                             [--init] [--print-sql] RUN_DIR [RUN_DIR ...]

Standard library only: the SQL goes to `psql` (ON_ERROR_STOP, one transaction per call).
--init creates the schema and the six tables first (analysis/schema.sql, idempotent).
Loading a run whose label (directory name) is already present replaces it.

Metrics written (Evaluation section 5), from the measured phase only:
- per op and window (all, baseline, burst, after): count, median_us, p95_us, p99_us
  (nearest rank). baseline = before the first t_request; burst = first t_request to the
  last t_clean (or to the end if a request is censored); after = the rest.
- run level (window all, op '-'): logical_bytes, write_amplification, flush, compaction
  and WAL bytes, block / access-removal / managed-file latency medians "of completed",
  completion_fraction, erasure_throughput_per_s (only if every request completed), and
  deadline_miss_fraction (C, D).
"""
import argparse
import csv
import hashlib
import json
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))

EXPERIMENTS = [
    ("E1", "What do the mechanisms cost normal operations?",
     "Configuration only; no erasure during the measured phase",
     "Read, write and historical-query latency; write and space amplification", "A-D"),
    ("E2", "How does erasure latency change with the number of requests?",
     "Erasure fraction 0.1%, 1%, 5%, 10% of subjects, issued as one burst",
     "Access-removal and managed-file latency (censored runs flagged); throughput; compaction overhead", "A-D"),
    ("E3", "How do deadline, budget and coalescing change cleanup?",
     "D_cleanup 1 s, 5 s, 30 s; B 1, 2, 4; coalescing off, on (one factor at a time)",
     "Managed-file latency; deadline misses; write amplification; foreground p95", "C, D"),
    ("E4", "How does data size matter?",
     "Subjects 1,000 / 10,000 / 100,000; versions per record 1 / 4 / 16 (one at a time)", "All metrics", "A-D"),
    ("E5", "What does cleanup do to foreground traffic?", "Burst of 5% erasures versus no burst",
     "Read and write p95 and p99 per 1-second window around the burst", "A-D"),
    ("E6", "What do history and tombstones do to historical queries?",
     "Versions per record 1 / 4 / 16; before versus after the burst", "Historical-query latency", "A-D"),
    ("PILOT", "Week 9 pilot: run time per size and LSM depth (Evaluation section 3)",
     "Subjects 1,000 / 10,000 / 100,000", "Run time; deepest LSM level with files", "D"),
]

ENV_FIELDS = ["cpu_model", "cpu_cores_online", "cgroup_cpu_max", "ram", "disk_model", "os", "kernel", "compiler",
              "build_type", "cxx_flags", "rocksdb_version", "openssl_version", "forgetlsm_version", "git_commit",
              "git_dirty", "pinned_rocksdb_options"]


def q(v):
    """SQL literal."""
    if v is None:
        return "NULL"
    if isinstance(v, bool):
        return "TRUE" if v else "FALSE"
    if isinstance(v, (int, float)):
        return repr(v)
    return "'" + str(v).replace("'", "''") + "'"


def pct(sorted_vals, p):
    if not sorted_vals:
        return None
    k = max(0, min(len(sorted_vals) - 1, int(-(-p * len(sorted_vals) // 100)) - 1))  # nearest rank
    return sorted_vals[k]


def median(vals):
    return pct(sorted(vals), 50) if vals else None


def run_sql(run_dir, experiment):
    label = os.path.basename(os.path.normpath(run_dir))
    man = json.load(open(os.path.join(run_dir, "manifest.json")))
    summ = json.load(open(os.path.join(run_dir, "summary.json")))
    stats = json.load(open(os.path.join(run_dir, "statistics.json")))
    with open(os.path.join(run_dir, "erasure_timeline.csv")) as f:
        timeline = list(csv.DictReader(f))
    with open(os.path.join(run_dir, "latency.csv")) as f:
        lat = list(csv.DictReader(f))

    env = {k: man[k] for k in ENV_FIELDS}
    fingerprint = hashlib.sha256(json.dumps(env, sort_keys=True).encode()).hexdigest()
    cfg = (man["config"], man["encrypt"], man["cleanup"], man["cleanup_budget"], man["coalesce"],
           float(man["cleanup_deadline_s"]), man["filecheck_poll_ms"])
    cfg_where = ("name = %s AND cleanup_budget = %s AND coalesce = %s AND cleanup_deadline_s = %s "
                 "AND filecheck_poll_ms = %s" % (q(cfg[0]), q(cfg[3]), q(cfg[4]), q(cfg[5]), q(cfg[6])))
    sql = []
    for e in EXPERIMENTS:
        sql.append("INSERT INTO experiment VALUES (%s) ON CONFLICT (experiment_id) DO NOTHING;" % ", ".join(map(q, e)))
    sql.append("INSERT INTO configuration (name, encrypt, cleanup, cleanup_budget, coalesce, cleanup_deadline_s, "
               "filecheck_poll_ms) VALUES (%s) ON CONFLICT DO NOTHING;" % ", ".join(map(q, cfg)))
    env_vals = [fingerprint] + [env[k] for k in ENV_FIELDS[:-1]] + [json.dumps(env["pinned_rocksdb_options"])]
    sql.append("INSERT INTO environment (fingerprint, %s) VALUES (%s, %s::jsonb) ON CONFLICT (fingerprint) DO NOTHING;"
               % (", ".join(ENV_FIELDS), ", ".join(map(q, env_vals[:-1])), q(env_vals[-1])))
    sql.append("DELETE FROM run WHERE run_label = %s;" % q(label))
    run_cols = {
        "run_label": label, "experiment_id": experiment, "trace_file": man["trace_file"],
        "trace_sha256": man["trace_sha256"], "seed": man["seed"], "threads": man["threads"],
        "start_day": man["start_day"], "tmax_s": float(man["tmax_s"]), "page_cache_dropped": man["page_cache_dropped"],
        "operations": summ["operations"], "unexpected_statuses": summ["unexpected_statuses"], "valid": summ["valid"],
        "requests": summ["requests"], "completed": summ["completed"], "censored": summ["censored"],
        "replay_s": float(summ["replay_s"]), "load_flush_compact_s": float(summ["load_flush_compact_s"]),
        "observe_s": float(summ["observe_s"]), "verify_log": summ["verify_log"],
        "deepest_level_with_files": stats["deepest_level_with_files"],
    }
    sql.append("INSERT INTO run (%s, configuration_id, environment_id) VALUES (%s, "
               "(SELECT configuration_id FROM configuration WHERE %s), "
               "(SELECT environment_id FROM environment WHERE fingerprint = %s));"
               % (", ".join(run_cols), ", ".join(map(q, run_cols.values())), cfg_where, q(fingerprint)))
    rid = "(SELECT run_id FROM run WHERE run_label = %s)" % q(label)

    def num(x):
        return int(x) if x not in ("", None) else None
    for r in timeline:
        vals = [num(r["seq"]), r["request_id"], r["state"]] + [num(r[k]) for k in (
            "t_request", "t_authorized", "t_blocked", "t_key_removed", "t_tombstoned", "t_clean")] + [r["censored"] == "1"]
        sql.append("INSERT INTO erasure_timeline VALUES (%s, %s);" % (rid, ", ".join(map(q, vals))))

    metrics = []  # (window, op, name, value, unit)
    measure_start = summ.get("phase_start_us", {}).get("measure")
    requests = [r for r in timeline if r["t_request"]]
    first_req = min((int(r["t_request"]) for r in requests), default=None)
    cleans = [int(r["t_clean"]) for r in timeline if r["t_clean"]]
    burst_end = max(cleans) if cleans and len(cleans) == len(timeline) else None
    by = {}
    for row in lat:
        start = int(row["start_us"])
        if measure_start is None or start < measure_start:
            continue
        if first_req is None or start < first_req:
            win = "baseline"
        elif burst_end is None or start <= burst_end:
            win = "burst"
        else:
            win = "after"
        for w in ("all", win):
            by.setdefault((w, row["op"]), []).append(int(row["latency_us"]))
    for (w, op), vals in sorted(by.items()):
        vals.sort()
        metrics += [(w, op, "count", len(vals), "ops"), (w, op, "median_us", pct(vals, 50), "us"),
                    (w, op, "p95_us", pct(vals, 95), "us"), (w, op, "p99_us", pct(vals, 99), "us")]

    t = stats["rocksdb_tickers"]
    logical = stats["logical_bytes_written"]
    flush, comp_w, comp_r, wal = (t.get("rocksdb.flush.write.bytes", 0), t.get("rocksdb.compact.write.bytes", 0),
                                  t.get("rocksdb.compact.read.bytes", 0), t.get("rocksdb.wal.bytes", 0))
    run_level = [("logical_bytes", logical, "bytes"), ("flush_write_bytes", flush, "bytes"),
                 ("compaction_write_bytes", comp_w, "bytes"), ("compaction_read_bytes", comp_r, "bytes"),
                 ("wal_bytes", wal, "bytes"),
                 ("write_amplification", (flush + comp_w + wal) / logical if logical else None, "ratio")]
    done = [r for r in timeline if r["t_clean"] and r["t_authorized"]]
    blocked = [int(r["t_blocked"]) - int(r["t_authorized"]) for r in timeline if r["t_blocked"] and r["t_authorized"]]
    key_col = "t_key_removed" if man["encrypt"] else "t_blocked"
    access = [int(r[key_col]) - int(r["t_authorized"]) for r in timeline if r[key_col] and r["t_authorized"]]
    managed = [int(r["t_clean"]) - int(r["t_authorized"]) for r in done]
    run_level += [("block_latency_median_us", median(blocked), "us"),
                  ("access_removal_latency_median_us", median(access), "us"),
                  ("managed_file_latency_median_us_of_completed", median(managed), "us")]
    if timeline:
        run_level.append(("completion_fraction", summ["completed"] / len(timeline), "ratio"))
        if summ["completed"] == len(timeline) and cleans:
            span = (max(cleans) - first_req) / 1e6
            run_level.append(("erasure_throughput_per_s", len(timeline) / span if span > 0 else None, "requests/s"))
        if man["cleanup"] == "prioritized":
            run_level.append(("deadline_miss_fraction", stats["cleanup"]["deadline_missed"] / len(timeline), "ratio"))
    metrics += [("all", "-", n, v, u) for n, v, u in run_level]
    for m in metrics:
        sql.append('INSERT INTO metric (run_id, "window", op, name, value, unit) VALUES (%s, %s);'
                   % (rid, ", ".join(map(q, m))))
    return label, sql


def main(argv):
    ap = argparse.ArgumentParser(description="Load fl_bench runs into the PostgreSQL catalogue.")
    ap.add_argument("runs", nargs="+", metavar="RUN_DIR")
    ap.add_argument("--db", default="forgetlsm")
    ap.add_argument("--schema", default="public")
    ap.add_argument("--experiment", choices=[e[0] for e in EXPERIMENTS])
    ap.add_argument("--init", action="store_true", help="create the schema and tables first")
    ap.add_argument("--print-sql", action="store_true", help="print the SQL instead of running psql")
    a = ap.parse_args(argv)
    if not a.schema.replace("_", "").isalnum():
        ap.error("--schema must be letters, digits and underscores")
    sql = ["SET client_min_messages = warning;"]
    if a.init:
        sql.append("CREATE SCHEMA IF NOT EXISTS %s;" % a.schema)
    sql.append("SET search_path TO %s;" % a.schema)
    if a.init:
        sql.append(open(os.path.join(HERE, "schema.sql")).read())
    labels = []
    for d in a.runs:
        for f in ("manifest.json", "summary.json", "statistics.json", "erasure_timeline.csv", "latency.csv"):
            if not os.path.isfile(os.path.join(d, f)):
                ap.error("%s: missing %s (not an fl_bench output directory)" % (d, f))
        label, s = run_sql(d, a.experiment)
        labels.append(label)
        sql += s
    text = "\n".join(sql) + "\n"
    if a.print_sql:
        sys.stdout.write(text)
        return 0
    p = subprocess.run(["psql", "-X", "-q", "-v", "ON_ERROR_STOP=1", "--single-transaction", "-d", a.db, "-f", "-"],
                       input=text, text=True, capture_output=True)
    if p.returncode != 0:
        sys.stderr.write(p.stderr)
        return 1
    print("loaded %d run(s) into %s.%s: %s" % (len(labels), a.db, a.schema, ", ".join(labels)))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
