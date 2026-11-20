"""Measured fl_bench runs for the Results screen (Prompt 19, ADR-28).

Reads only the files fl_bench wrote in one run directory (manifest.json, summary.json,
statistics.json, erasure_timeline.csv, latency.csv) and reduces them to what the console
draws. Formulas are the ones in analysis/load_catalogue.py (nearest-rank percentiles over the
measured phase; write amplification = (flush + compaction write + WAL bytes) / logical bytes),
so the console and the PostgreSQL catalogue show the same numbers.
"""
from __future__ import annotations

import csv
import json
import os
import re
from datetime import datetime, timezone
from typing import Optional

RUN_NAME = re.compile(r"^[A-Za-z0-9_][A-Za-z0-9_.-]*$")
STAMPS = ("t_request", "t_authorized", "t_blocked", "t_key_removed", "t_tombstoned", "t_clean")
_cache: dict = {}


def pct(sorted_vals, p):
    """Nearest rank, as analysis/load_catalogue.py."""
    if not sorted_vals:
        return None
    k = max(0, min(len(sorted_vals) - 1, int(-(-p * len(sorted_vals) // 100)) - 1))
    return sorted_vals[k]


def written_at(path: str) -> Optional[str]:
    """When fl_bench wrote the file (UTC, ISO 8601), so the console can show the newest run first."""
    try:
        return datetime.fromtimestamp(os.path.getmtime(path), timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
    except OSError:
        return None


def _load(path):
    with open(path) as f:
        return json.load(f)


def subjects(run_dir: str, manifest: dict) -> Optional[int]:
    """Subject count from the trace header the run replayed; None when the trace is gone."""
    tf = manifest.get("trace_file") or ""
    for cand in (tf, os.path.join(os.path.dirname(os.path.abspath(run_dir)), os.path.basename(tf))):
        if cand and os.path.isfile(cand):
            try:
                with open(cand) as f:
                    return int(json.loads(f.readline())["trace_header"]["generator"]["subjects"])
            except (OSError, ValueError, KeyError, TypeError):
                return None
    return None


def label(run_dir: str) -> dict:
    m = _load(os.path.join(run_dir, "manifest.json"))
    return {"config": m.get("config"), "seed": m.get("seed"), "subjects": subjects(run_dir, m),
            "commit": m.get("git_commit"), "dirty": m.get("git_dirty"), "encrypt": m.get("encrypt"),
            "cleanup": m.get("cleanup")}


def _num(s):
    return int(s) if s not in ("", None) else None


def _latency(path: str, measure_start: Optional[int]):
    by: dict = {}
    with open(path) as f:
        for row in csv.DictReader(f):
            if measure_start is not None and int(row["start_us"]) < measure_start:
                continue
            by.setdefault(row["op"], []).append(int(row["latency_us"]))
    out = []
    for op in sorted(by):
        v = sorted(by[op])
        out.append({"op": op, "count": len(v), "p50": pct(v, 50), "p95": pct(v, 95), "p99": pct(v, 99),
                    "max": v[-1]})
    return out


def detail(run_dir: str) -> dict:
    """Everything the Results screen draws for one run. Cached by the files' mtimes."""
    files = ("manifest.json", "summary.json", "statistics.json", "erasure_timeline.csv", "latency.csv")
    key = (run_dir, tuple(os.path.getmtime(os.path.join(run_dir, f)) for f in files))
    if key in _cache:
        return _cache[key]
    man = _load(os.path.join(run_dir, "manifest.json"))
    summ = _load(os.path.join(run_dir, "summary.json"))
    stats = _load(os.path.join(run_dir, "statistics.json"))
    with open(os.path.join(run_dir, "erasure_timeline.csv")) as f:
        timeline = [{"seq": int(r["seq"]), "request_id": r["request_id"], "state": r["state"],
                     **{k: _num(r[k]) for k in STAMPS}, "censored": r["censored"] == "1"}
                    for r in csv.DictReader(f)]
    t = stats.get("rocksdb_tickers", {})
    logical = stats.get("logical_bytes_written", 0)
    flush, comp_w, comp_r, wal = (t.get("rocksdb.flush.write.bytes", 0), t.get("rocksdb.compact.write.bytes", 0),
                                  t.get("rocksdb.compact.read.bytes", 0), t.get("rocksdb.wal.bytes", 0))
    cfs = {name: {"files_per_level": cf.get("files_per_level", []), "live_sst_bytes": cf.get("live_sst_bytes", 0),
                  "estimate_num_keys": cf.get("estimate_num_keys", 0)}
           for name, cf in stats.get("column_families", {}).items()}
    out = {
        "label": label(run_dir),
        "summary": {k: summ.get(k) for k in ("operations", "requests", "completed", "censored", "valid",
                                             "unexpected_statuses", "replay_s", "observe_s", "verify_log",
                                             "phase_start_us")},
        "environment": {k: man.get(k) for k in ("cpu_model", "threads", "cgroup_cpu_max", "rocksdb_version",
                                                "build_type", "cleanup_budget", "cleanup_deadline_s")},
        "timeline": timeline,
        "latency": _latency(os.path.join(run_dir, "latency.csv"), summ.get("phase_start_us", {}).get("measure")),
        "write": {"logical_bytes": logical, "flush_bytes": flush, "compaction_write_bytes": comp_w,
                  "compaction_read_bytes": comp_r, "wal_bytes": wal,
                  "write_amplification": (flush + comp_w + wal) / logical if logical else None},
        "lsm": {"deepest_level": stats.get("deepest_level_with_files"), "column_families": cfs},
        "cleanup": stats.get("cleanup", {}),
    }
    if len(_cache) >= 8:  # a few runs; each is a few MB of CSV to re-read
        _cache.pop(next(iter(_cache)))
    _cache[key] = out
    return out
