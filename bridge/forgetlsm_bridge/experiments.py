"""Experiment cells for the Results screen (Prompt 20, ADR-31): per-run statistics from fl_bench's
files and, per cell, the median of the per-run statistics with the min-max range
(docs/evaluation.md section 4).

Rules, as in the evaluation protocol and the catalogue loader (analysis/load_catalogue.py):
- Latency percentiles are nearest rank over the measured phase; windows: baseline = before the
  first erasure request, burst = from it until the last request is COMPLETED (or the end, when
  not every request completed), after = the rest.
- Managed-file latency = t_clean - t_authorized over completed requests ("of completed"). A run
  where fewer than half the requests completed is censored: its value is "> T_max", never a
  number. A cell's median is "> T_max" when the median run is censored (censored runs sort
  above every number).
- Access-removal latency = t_key_removed (encryption on) or t_blocked (off) - t_authorized.
- Write amplification = (flush + compaction write + WAL bytes) / logical bytes.
Run directories are results/<experiment>/<E>_<cell>_r<n> (symlinks to results/runs/, made by
scripts/run_all.py); the cell name holds the parameters.
"""
from __future__ import annotations

import csv
import json
import os
import re
from statistics import median
from typing import Optional

from . import results as RS

CELL = re.compile(r"^(?P<exp>E[1-6])_(?P<cell>(?P<config>[ABCD])_s(?P<subjects>\d+)_v(?P<versions>\d+)_f(?P<frac>[0-9p]+)"
                  r"_dl(?P<deadline>\d+)_b(?P<budget>\d+)_c(?P<coalesce>[01]))_r(?P<run>\d+)$")
OPS = ("read_current", "read_valid_at", "read_known_at", "read_bitemporal", "correct")
SERIES_BEFORE_S, SERIES_AFTER_S = 20, 60
_CACHE: dict = {}


def parse(name: str) -> Optional[dict]:
    m = CELL.match(name)
    if not m:
        return None
    g = m.groupdict()
    return {"experiment": g["exp"], "cell": g["cell"], "run": int(g["run"]), "config": g["config"],
            "subjects": int(g["subjects"]), "versions": int(g["versions"]),
            "erasure_pct": float(g["frac"].replace("p", ".")), "deadline_s": int(g["deadline"]),
            "budget": int(g["budget"]), "coalesce": g["coalesce"] == "1"}


def _pcts(vals):
    if not vals:
        return None
    vals.sort()
    return {"count": len(vals), "p50": RS.pct(vals, 50), "p95": RS.pct(vals, 95), "p99": RS.pct(vals, 99)}


def run_metrics(run_dir: str) -> dict:
    """Per-run statistics, cached by the files' modification times."""
    files = [os.path.join(run_dir, f) for f in ("manifest.json", "summary.json", "statistics.json",
                                                 "erasure_timeline.csv", "latency.csv")]
    key = (os.path.realpath(run_dir), tuple(os.path.getmtime(f) for f in files))
    if key in _CACHE:
        return _CACHE[key]
    man, summ, stats = (json.load(open(f)) for f in files[:3])
    with open(files[3]) as f:
        tl = list(csv.DictReader(f))
    n = lambda s: int(s) if s not in ("", None) else None  # noqa: E731
    requests, completed = summ["requests"], summ["completed"]
    first_req = min((n(r["t_request"]) for r in tl if r["t_request"]), default=None)
    cleans = [n(r["t_clean"]) for r in tl if r["t_clean"]]
    burst_end = max(cleans) if tl and len(cleans) == len(tl) else None
    measure = summ.get("phase_start_us", {}).get("measure")
    win = {w: {op: [] for op in OPS} for w in ("all", "baseline", "burst", "after")}
    series: dict = {}
    with open(files[4]) as f:
        for row in csv.DictReader(f):
            op = row["op"]
            if op not in OPS:
                continue
            start, lat = int(row["start_us"]), int(row["latency_us"])
            if measure is not None and start < measure:
                continue
            w = ("baseline" if first_req is None or start < first_req
                 else "burst" if burst_end is None or start <= burst_end else "after")
            win["all"][op].append(lat)
            win[w][op].append(lat)
            if first_req is not None and op in ("read_current", "correct"):
                sec = (start - first_req) // 1_000_000
                if -SERIES_BEFORE_S <= sec < SERIES_AFTER_S:
                    series.setdefault(sec, {"read_current": [], "correct": []})[op].append(lat)
    ops = {w: {op: _pcts(v) for op, v in d.items()} for w, d in win.items()}
    enc = bool(man["encrypt"])
    acc_col = "t_key_removed" if enc else "t_blocked"
    managed = [n(r["t_clean"]) - n(r["t_authorized"]) for r in tl if r["t_clean"] and r["t_authorized"]]
    access = [n(r[acc_col]) - n(r["t_authorized"]) for r in tl if r[acc_col] and r["t_authorized"]]
    block = [n(r["t_blocked"]) - n(r["t_authorized"]) for r in tl if r["t_blocked"] and r["t_authorized"]]
    t = stats["rocksdb_tickers"]
    logical = stats["logical_bytes_written"]
    wa = ((t.get("rocksdb.flush.write.bytes", 0) + t.get("rocksdb.compact.write.bytes", 0) +
           t.get("rocksdb.wal.bytes", 0)) / logical) if logical else None
    censored = requests > 0 and completed * 2 < requests
    out = {
        "valid": summ["valid"], "requests": requests, "completed": completed,
        "completion_fraction": completed / requests if requests else None,
        "censored": censored, "tmax_s": float(summ["tmax_s"]),
        "managed_median_us": None if (censored or not managed) else median(managed),
        "access_median_us": median(access) if access else None,
        "block_median_us": median(block) if block else None,
        "deadline_missed": stats.get("cleanup", {}).get("deadline_missed") if man["cleanup"] == "prioritized" else None,
        "write_amplification": wa, "replay_s": float(summ["replay_s"]),
        "deepest_level": stats.get("deepest_level_with_files"),
        "ops": ops,
        "series": [{"t": s, "read_current_p95": RS.pct(sorted(v["read_current"]), 95) if v["read_current"] else None,
                    "correct_p95": RS.pct(sorted(v["correct"]), 95) if v["correct"] else None}
                   for s, v in sorted(series.items())],
        "label": RS.label(run_dir),
    }
    _CACHE[key] = out
    return out


def _agg(vals, over=None):
    """Median and min-max of per-run values; `over` marks censored runs ("> T_max")."""
    over = over or [False] * len(vals)
    nums = [v for v, o in zip(vals, over) if v is not None and not o]
    k = sum(1 for o in over if o)
    if not nums and not k:
        return None
    ranked = sorted([(0, v) for v in nums] + [(1, 0)] * k)
    mid = ranked[(len(ranked) - 1) // 2] if len(ranked) % 2 else None
    if len(ranked) % 2:
        over_tmax = mid[0] == 1
        med = None if over_tmax else mid[1]
    else:  # even count: mean of the two middle ones, censored if either is
        a, b = ranked[len(ranked) // 2 - 1], ranked[len(ranked) // 2]
        over_tmax = a[0] == 1 or b[0] == 1
        med = None if over_tmax else (a[1] + b[1]) / 2
    return {"median": med, "over_tmax": over_tmax, "min": min(nums) if nums else None,
            "max": max(nums) if nums else None, "runs": len(vals), "runs_over_tmax": k}


def cells(base: str, experiment: str) -> dict:
    groups: dict = {}
    skipped = []
    for name in sorted(os.listdir(base)) if os.path.isdir(base) else []:
        p = parse(name)
        d = os.path.join(base, name)
        if not p or p["experiment"] != experiment:
            skipped.append(name)
            continue
        try:
            m = run_metrics(d)
        except (OSError, ValueError, KeyError):
            skipped.append(name)
            continue
        groups.setdefault(p["cell"], {"params": {k: v for k, v in p.items() if k not in ("experiment", "run")},
                                      "runs": []})["runs"].append({"run": p["run"], "name": name, **m})
    out = []
    for cell, g in groups.items():
        rs = sorted(g["runs"], key=lambda r: r["run"])
        lab = rs[0]["label"]
        agg = {
            "managed_median_us": _agg([r["managed_median_us"] for r in rs], [r["censored"] for r in rs])
            if rs[0]["requests"] else None,
            "access_median_us": _agg([r["access_median_us"] for r in rs]),
            "block_median_us": _agg([r["block_median_us"] for r in rs]),
            "completion_fraction": _agg([r["completion_fraction"] for r in rs]),
            "deadline_missed": _agg([r["deadline_missed"] for r in rs]),
            "write_amplification": _agg([r["write_amplification"] for r in rs]),
            "replay_s": _agg([r["replay_s"] for r in rs]),
        }
        for w in ("all", "baseline", "burst", "after"):
            for op in OPS:
                for q in ("p50", "p95", "p99"):
                    agg["%s.%s.%s" % (w, op, q)] = _agg([(r["ops"][w][op] or {}).get(q) for r in rs])
        secs = sorted({s["t"] for r in rs for s in r["series"]})
        series = []
        for s in secs:
            pts = [next((x for x in r["series"] if x["t"] == s), None) for r in rs]
            series.append({"t": s,
                           "read_current_p95": (_agg([p["read_current_p95"] if p else None for p in pts]) or {}).get("median"),
                           "correct_p95": (_agg([p["correct_p95"] if p else None for p in pts]) or {}).get("median")})
        out.append({"cell": cell, "params": g["params"], "label": lab,
                    "commits": sorted({r["label"]["commit"] for r in rs if r["label"].get("commit")}),
                    "valid_runs": sum(1 for r in rs if r["valid"]),
                    "runs": [{k: r[k] for k in ("run", "name", "valid", "requests", "completed", "censored", "tmax_s",
                                                 "managed_median_us", "write_amplification", "replay_s")} for r in rs],
                    "agg": agg, "series": series})
    order = {"A": 0, "B": 1, "C": 2, "D": 3}
    out.sort(key=lambda c: (c["params"]["subjects"], c["params"]["versions"], c["params"]["erasure_pct"],
                            c["params"]["deadline_s"], c["params"]["budget"], c["params"]["coalesce"],
                            order[c["params"]["config"]]))
    # ADR-33: cells deferred to future work are hidden from the charts and listed by name
    deferred = []
    plan = os.path.join(os.path.dirname(os.path.abspath(base)), "run_all", "plan.json")
    try:
        for c in json.load(open(plan)):
            if experiment in c.get("experiments", []) and str(c.get("status", "")).startswith("deferred"):
                deferred.append(c["cell"])
    except (OSError, ValueError):
        pass
    out = [c for c in out if c["cell"] not in deferred]
    return {"experiment": experiment, "measured": True, "cells": out, "skipped": skipped, "deferred": deferred}
