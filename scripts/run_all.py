#!/usr/bin/env python3
"""Run the experiment cells of docs/evaluation.md section 3 (E1-E6), three runs per cell, and
load every finished run into the PostgreSQL catalogue (ADR-31).

  scripts/run_all.sh [--only E1,E2] [--runs 3] [--dry-run] [--bin PATH] [--no-load]

Resumable: every finished run is appended to results/run_all/manifest.jsonl (cell, run number,
seed, commit, directory, outcome). A rerun skips finished runs; a run directory without a
manifest line is an interrupted run and is deleted and redone.

Layout:
  results/traces/<trace>.jsonl          one trace per workload shape, seed 42 (same trace for
                                        every configuration and repetition)
  results/runs/<cell>_r<n>/             the fl_bench output of one real run
  results/E<k>/E<k>_<cell>_r<n>  ->     a symlink per experiment that uses the run (E5 and E6
                                        reuse runs of E1, E2 and E4); the Results screen lists these
  results/run_all/run_all.log           every start, finish, heat wait and redo

Each run: sync and a page-cache drop attempt (without root the drop fails and the run is
recorded with page_cache_dropped = false), the heat guard (wait while the CPU package is above
80 C until it is below 70 C; above 85 C during a run, sustained for three consecutive 5-second
samples (15 s): stop it, cool below 70 C, redo it; single-sample spikes are logged, not acted on
(the package jumps to ~96 C for under 5 s on turbo bursts); a run stopped three times for heat,
i.e. still hot after two cool-downs, ends the script with exit 3), then fl_bench under nice -n 10 with
--threads FL_JOBS (default 3). An invalid run (unexpected status) is redone up to twice; after
that it is recorded as invalid and loaded with valid = false, and the script goes on.
"""
import argparse
import datetime
import glob
import json
import os
import shutil
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
RES = os.path.join(ROOT, "results")
STATE = os.path.join(RES, "run_all")
MANIFEST = os.path.join(STATE, "manifest.jsonl")
LOG = os.path.join(STATE, "run_all.log")
SEED = 42
SCHEMA = "experiments"
HOT, COOL, ABORT = 80.0, 70.0, 85.0

BASE = dict(subjects=10000, versions=4, frac=5, deadline=5, budget=1, coalesce=0)


def cell_name(cfg, p):
    return "%s_s%d_v%d_f%s_dl%d_b%d_c%d" % (cfg, p["subjects"], p["versions"], fmt(p["frac"]),
                                          p["deadline"], p["budget"], p["coalesce"])


def fmt(x):
    return ("%g" % x).replace(".", "p")


def trace_name(p):
    return "s%d_v%d_f%s" % (p["subjects"], p["versions"], fmt(p["frac"]))


def plan():
    """Cells in run order, each with the experiments that use it (evaluation.md section 3)."""
    cells = {}

    def add(exp, cfg, **over):
        p = dict(BASE, **over)
        n = cell_name(cfg, p)
        c = cells.setdefault(n, {"cell": n, "config": cfg, "params": p, "experiments": []})
        if exp not in c["experiments"]:
            c["experiments"].append(exp)

    for cfg in "ABCD":                                   # E1: no erasure in the measured phase
        add("E1", cfg, frac=0)
    for f in (0.1, 1, 5, 10):                            # E2: erasure fraction, one burst
        for cfg in "ABCD":
            add("E2", cfg, frac=f)
    for cfg in "CD":                                     # E3: one factor at a time
        add("E3", cfg)
        for dl in (1, 30):
            add("E3", cfg, deadline=dl)
        for b in (2, 4):
            add("E3", cfg, budget=b)
        add("E3", cfg, coalesce=1)
    for cfg in "ABCD":                                   # E4: data size, one factor at a time
        add("E4", cfg)
        for s in (1000, 100000):
            add("E4", cfg, subjects=s)
        for v in (1, 16):
            add("E4", cfg, versions=v)
    for cfg in "ABCD":                                   # E5: burst (E2 5%) vs no burst (E1)
        add("E5", cfg)
        add("E5", cfg, frac=0)
    for cfg in "ABCD":                                   # E6: versions 1/4/16, before vs after the burst
        for v in (1, 4, 16):
            add("E6", cfg, versions=v)
    order = {"E1": 1, "E2": 2, "E3": 3, "E4": 4, "E5": 5, "E6": 6}
    out = list(cells.values())
    # first experiment decides the order; the 100,000-subject cells go last (longest)
    out.sort(key=lambda c: (min(order[e] for e in c["experiments"]), c["params"]["subjects"] == 100000))
    return out


def log(msg):
    line = "%s %s" % (datetime.datetime.now().strftime("%Y-%m-%d %H:%M:%S"), msg)
    print(line, flush=True)
    with open(LOG, "a") as f:
        f.write(line + "\n")


def package_temp():
    for h in glob.glob("/sys/class/hwmon/hwmon*"):
        try:
            if open(os.path.join(h, "name")).read().strip() != "coretemp":
                continue
            for lab in glob.glob(os.path.join(h, "temp*_label")):
                if open(lab).read().startswith("Package"):
                    return int(open(lab.replace("_label", "_input")).read()) / 1000.0
        except OSError:
            pass
    return None


def cool_down(why):
    t = package_temp()
    if t is None:
        return
    start = time.time()
    log("HEAT wait (%s): package %.0f C, waiting for < %.0f C" % (why, t, COOL))
    while t is not None and t >= COOL:
        time.sleep(10)
        t = package_temp()
    log("HEAT ok after %d s: package %.0f C" % (time.time() - start, t))


def drop_caches():
    subprocess.run(["sync"])
    try:
        with open("/proc/sys/vm/drop_caches", "w") as f:
            f.write("3\n")
        return True
    except OSError:
        return False


def git_commit(src):
    return subprocess.run(["git", "-C", src, "rev-parse", "HEAD"], capture_output=True, text=True).stdout.strip()


def finished():
    done = {}
    if os.path.exists(MANIFEST):
        for line in open(MANIFEST):
            if line.strip():
                r = json.loads(line)
                done[(r["cell"], r["run"])] = r
    return done


def ensure_trace(p, dry):
    t = os.path.join(RES, "traces", trace_name(p) + ".jsonl")
    if os.path.exists(t) or dry:
        return t
    os.makedirs(os.path.dirname(t), exist_ok=True)
    log("trace %s: generating" % os.path.basename(t))
    subprocess.run(["nice", "-n", "10", sys.executable, os.path.join(ROOT, "scripts", "gen_traces.py"),
                    "--subjects", str(p["subjects"]), "--versions", str(p["versions"]),
                    "--erasure-frac", "%g" % (p["frac"] / 100.0), "--seed", str(SEED), "--out", t + ".tmp"],
                   check=True)
    os.rename(t + ".tmp", t)
    return t


def link_and_load(c, run_dir, n, load):
    for e in c["experiments"]:
        d = os.path.join(RES, e)
        os.makedirs(d, exist_ok=True)
        ln = os.path.join(d, "%s_%s_r%d" % (e, c["cell"], n))
        if not os.path.islink(ln):
            os.symlink(os.path.relpath(run_dir, d), ln)
        if load:
            r = subprocess.run([sys.executable, os.path.join(ROOT, "analysis", "load_catalogue.py"),
                                "--schema", SCHEMA, "--init", "--experiment", e, ln],
                               capture_output=True, text=True)
            if r.returncode:
                log("LOAD FAILED %s: %s" % (os.path.basename(ln), (r.stdout + r.stderr).strip()[-400:]))
            else:
                log("loaded %s into %s" % (os.path.basename(ln), SCHEMA))


def one_run(bin_, c, trace, n, threads):
    """Returns (outcome, wall_s, heat_redos). outcome: ok, invalid, failed."""
    out = os.path.join(RES, "runs", "%s_r%d" % (c["cell"], n))
    p = c["params"]
    heat = 0
    attempts = 0
    while True:
        if os.path.exists(out):
            shutil.rmtree(out)
        t = package_temp()
        if t is not None and t > HOT:
            cool_down("before %s r%d" % (c["cell"], n))
        dropped = drop_caches()
        cmd = ["nice", "-n", "10", bin_, "--trace", trace, "--config", c["config"], "--out", out,
               "--threads", str(threads), "--deadline-s", str(p["deadline"]), "--budget", str(p["budget"]),
               "--coalesce", "on" if p["coalesce"] else "off"]
        if dropped:
            cmd.append("--caches-dropped")
        log("start %s r%d (attempt %d, page cache %s)" % (c["cell"], n, attempts + heat + 1,
                                                          "dropped" if dropped else "not dropped: no permission"))
        start = time.time()
        with open(os.path.join(STATE, "fl_bench.out"), "a") as fo:
            fo.write("== %s r%d\n" % (c["cell"], n))
            fo.flush()
            proc = subprocess.Popen(cmd, stdout=fo, stderr=subprocess.STDOUT)
            hot = False
            streak = 0
            while proc.poll() is None:
                time.sleep(5)
                t = package_temp()
                streak = streak + 1 if (t is not None and t > ABORT) else 0
                if streak == 1:
                    log("HEAT spike %.0f C during %s r%d (abort only if sustained 15 s)" % (t, c["cell"], n))
                if streak >= 3:
                    hot = True
                    proc.terminate()
                    try:
                        proc.wait(30)
                    except subprocess.TimeoutExpired:
                        proc.kill()
                        proc.wait()
                    break
        wall = time.time() - start
        if hot:
            heat += 1
            log("HEAT abort %s r%d: above %.0f C for 15 s (%.0f C) after %d s (heat stop %d)" % (c["cell"], n, ABORT, t, wall, heat))
            if heat > 2:
                return "heat", wall, heat
            cool_down("redo %s r%d" % (c["cell"], n))
            continue
        rc = proc.returncode
        summ = os.path.join(out, "summary.json")
        valid = os.path.exists(summ) and json.load(open(summ)).get("valid") is True
        if rc == 0 and valid:
            return "ok", wall, heat
        attempts += 1
        kind = "invalid" if os.path.exists(summ) else "failed"
        log("%s %s r%d: exit %s after %d s (try %d of 3)" % (kind.upper(), c["cell"], n, rc, wall, attempts))
        if attempts >= 3:
            return kind, wall, heat


def main(argv):
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--only", default="E1,E2,E3,E4,E5,E6")
    ap.add_argument("--runs", type=int, default=3)
    ap.add_argument("--bin", default=os.environ.get("FL_BENCH", os.path.join(ROOT, "build", "src", "bench", "fl_bench")))
    ap.add_argument("--dry-run", action="store_true")
    ap.add_argument("--no-load", action="store_true")
    a = ap.parse_args(argv)
    want = set(a.only.split(","))
    threads = int(os.environ.get("FL_JOBS", "3"))
    os.makedirs(STATE, exist_ok=True)
    cells = [c for c in plan() if want & set(c["experiments"])]
    with open(os.path.join(STATE, "plan.json"), "w") as f:
        json.dump(plan(), f, indent=1)
    done = finished()
    todo = [(c, n) for c in cells for n in range(1, a.runs + 1) if (c["cell"], n) not in done]
    print("%d cells, %d runs selected, %d already finished, %d to run" %
          (len(cells), len(cells) * a.runs, len(cells) * a.runs - len(todo), len(todo)))
    if a.dry_run:
        for c, n in todo:
            print("  %s r%d  (%s)" % (c["cell"], n, ",".join(c["experiments"])))
        return 0
    src_dir = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(a.bin))))
    for c, n in todo:
        trace = ensure_trace(c["params"], False)
        outcome, wall, heat = one_run(a.bin, c, trace, n, threads)
        if outcome == "heat":
            log("STOP: %s r%d stopped for heat three times; nothing recorded for it" % (c["cell"], n))
            return 3
        run_dir = os.path.join(RES, "runs", "%s_r%d" % (c["cell"], n))
        rec = {"cell": c["cell"], "run": n, "seed": SEED, "config": c["config"], "params": c["params"],
               "experiments": c["experiments"], "dir": os.path.relpath(run_dir, ROOT), "outcome": outcome,
               "wall_s": round(wall, 1), "heat_redos": heat,
               "finished_at": datetime.datetime.now().isoformat(timespec="seconds")}
        man = os.path.join(run_dir, "manifest.json")
        if os.path.exists(man):
            m = json.load(open(man))
            rec["commit"], rec["dirty"] = m.get("git_commit"), m.get("git_dirty")
            s = json.load(open(os.path.join(run_dir, "summary.json")))
            rec["requests"], rec["completed"], rec["replay_s"] = s["requests"], s["completed"], s["replay_s"]
        else:
            rec["commit"] = git_commit(src_dir)
        with open(MANIFEST, "a") as f:
            f.write(json.dumps(rec, sort_keys=True) + "\n")
        log("done %s r%d: %s, %d s, %s/%s completed" % (c["cell"], n, outcome, wall, rec.get("completed"), rec.get("requests")))
        if outcome != "failed":
            link_and_load(c, run_dir, n, not a.no_load)
    log("all selected runs finished")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
