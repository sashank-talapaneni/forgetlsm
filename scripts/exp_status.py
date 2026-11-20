#!/usr/bin/env python3
"""Prints the "Experiment status" table: every planned cell (results/run_all/plan.json), clean runs
finished out of three, and the medians where they exist. Reads only the run manifest
(results/run_all/manifest.jsonl), so it is cheap enough to run while an experiment is active.

  python3 scripts/exp_status.py [--markdown]

A cell with no clean run shows "not run"; fewer than three shows "k of 3 runs". Managed-file
latency follows the censoring rule: "> T_max" when at least half of the clean runs had fewer than
half of their erasures clean by T_max; "no erasure" for E1 cells.
"""
import json
import os
import sys
from statistics import median

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
STATE = os.path.join(ROOT, "results", "run_all")


def fmt_us(v):
    if v is None:
        return "—"
    if v < 1000:
        return "%d µs" % round(v)
    if v < 1e6:
        return "%.1f ms" % (v / 1e3)
    return "%.1f s" % (v / 1e6)


def main(argv):
    plan = json.load(open(os.path.join(STATE, "plan.json")))
    recs = []
    if os.path.exists(os.path.join(STATE, "manifest.jsonl")):
        recs = [json.loads(l) for l in open(os.path.join(STATE, "manifest.jsonl")) if l.strip()]
    clean = {}
    sup = {}
    for r in recs:
        if r.get("superseded"):
            sup[r["cell"]] = sup.get(r["cell"], 0) + 1
        elif r.get("outcome") == "ok":
            clean.setdefault(r["cell"], {})[r["run"]] = r
    rows, tot, done = [], 0, 0
    for exp in ("E1", "E2", "E3", "E4", "E5", "E6"):
        for c in plan:
            if exp not in c["experiments"]:
                continue
            runs = list(clean.get(c["cell"], {}).values())
            k = len(runs)
            want = c.get("runs_planned", 3)
            if c.get("status", "").startswith("deferred"):
                rows.append((exp, c["cell"], "deferred (future work)", "—", "—", "—", "—", str(sup.get(c["cell"], 0))))
                continue
            if want == 0:
                rows.append((exp, c["cell"], "not run (cut, see ADR-33)", "—", "—", "—", "—", str(sup.get(c["cell"], 0))))
                continue
            if want == 1:
                state = "not run (1 planned)" if k == 0 else "1 run"
            else:
                state = "not run" if k == 0 else ("3 of 3" if k >= 3 else "%d of 3 runs" % k)
            ms = [r.get("metrics") or {} for r in runs]

            def med(key):
                v = [m[key] for m in ms if m.get(key) is not None]
                return median(v) if v else None
            if k == 0:
                managed = "—"
            elif c["params"]["frac"] == 0:
                managed = "no erasure"
            elif want == 1 and all(m.get("censored") for m in ms):
                managed = "1 run, pending at the timeout"
            elif 2 * sum(1 for m in ms if m.get("censored")) >= k:
                managed = "> T_max"
            else:
                managed = fmt_us(med("managed_median_us"))
            wa = med("write_amplification")
            rows.append((exp, c["cell"], state, fmt_us(med("read_current_p95_us")) if k else "—",
                         fmt_us(med("correct_p95_us")) if k else "—", managed,
                         "%.2f" % wa if wa is not None else "—", str(sup.get(c["cell"], 0))))
    unique_done = sum(min(len(clean.get(c["cell"], {})), c.get("runs_planned", 3)) for c in plan)
    planned = sum(c.get("runs_planned", 3) for c in plan)
    head = ("Experiment", "Cell", "Clean runs", "read_current p95", "correct p95", "Managed-file latency", "WA", "Superseded")
    print("Experiment status (%s): %d of %d planned distinct runs clean (ADR-33 plan); a cell shared by several "
          "experiments is listed under each. Medians over the clean runs." % (
              __import__("datetime").datetime.now().strftime("%Y-%m-%d %H:%M"), unique_done, planned))
    print()
    print("| " + " | ".join(head) + " |")
    print("|" + "---|" * len(head))
    for r in rows:
        print("| " + " | ".join(r) + " |")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
