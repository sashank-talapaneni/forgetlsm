#!/usr/bin/env python3
"""Run the experiment cells of docs/evaluation.md section 3 (E1-E6), three runs per cell, and
load every finished run into the PostgreSQL catalogue (ADR-31).

  scripts/run_all.sh [--only E1,E2] [--runs 3] [--dry-run] [--bin PATH] [--no-load] [--overlap on|off]
  scripts/run_all.sh --overlap-test         the overlap validity test (results/overlap_test/)

Order: every CPU-active cell first (configurations C and D, and A/B without erasure, whose runs
end when the replay ends), then the A/B cells with an erasure burst, whose runs sit in a long
idle wait (background cleanup observed until T_max). With --overlap on (only after the overlap
test passed, ADR-31), the next A/B run starts once the previous one is in its idle wait; at most
two runs exist at a time and never two active phases (a run is idle once its process uses under
30% of one core for 10 consecutive seconds, after at least 10 s). Catalogue loads wait until no
run is in its active phase.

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
            r = subprocess.run(["nice", "-n", "10", sys.executable, os.path.join(ROOT, "analysis", "load_catalogue.py"),
                                "--schema", SCHEMA, "--init", "--experiment", e, ln],
                               capture_output=True, text=True)
            if r.returncode:
                log("LOAD FAILED %s: %s" % (os.path.basename(ln), (r.stdout + r.stderr).strip()[-400:]))
            else:
                log("loaded %s into %s" % (os.path.basename(ln), SCHEMA))


def is_idle_cell(c):
    """A/B cells with an erasure burst: the run ends with a long idle wait (background cleanup)."""
    return c["config"] in "AB" and c["params"]["frac"] > 0


def cpu_ticks(pid):
    try:
        f = open("/proc/%d/stat" % pid).read().rsplit(")", 1)[1].split()
        return int(f[11]) + int(f[12])          # utime + stime
    except (OSError, IndexError, ValueError):
        return None


TICK = os.sysconf("SC_CLK_TCK")


class Run:
    """One fl_bench process: heat guard, idle detection, outcome."""

    def __init__(self, bin_, c, trace, n, threads, out=None):
        self.c, self.n, self.trace, self.bin, self.threads = c, n, trace, bin_, threads
        self.out = out or os.path.join(RES, "runs", "%s_r%d" % (c["cell"], n))
        self.heat = 0
        self.attempts = 0
        self.proc = None

    def name(self):
        return "%s r%d" % (self.c["cell"], self.n)

    def start(self):
        if os.path.exists(self.out):
            shutil.rmtree(self.out)
        t = package_temp()
        if t is not None and t > HOT:
            cool_down("before %s" % self.name())
        dropped = drop_caches()
        p = self.c["params"]
        cmd = ["nice", "-n", "10", self.bin, "--trace", self.trace, "--config", self.c["config"], "--out", self.out,
               "--threads", str(self.threads), "--deadline-s", str(p["deadline"]), "--budget", str(p["budget"]),
               "--coalesce", "on" if p["coalesce"] else "off"]
        if dropped:
            cmd.append("--caches-dropped")
        log("start %s (attempt %d, page cache %s)" % (self.name(), self.attempts + self.heat + 1,
                                                       "dropped" if dropped else "not dropped: no permission"))
        self.fo = open(os.path.join(STATE, "fl_bench.out"), "a")
        self.fo.write("== %s\n" % self.name())
        self.fo.flush()
        self.t0 = time.time()
        self.proc = subprocess.Popen(cmd, stdout=self.fo, stderr=subprocess.STDOUT)
        self.idle = False
        self.idle_streak = 0
        self.hot_streak = 0
        self.last = (time.time(), cpu_ticks(self.proc.pid) or 0)

    def poll(self, active):
        """Called about once per second. Returns None while running, else 'exited' or 'hot'."""
        if self.proc.poll() is not None:
            self.fo.close()
            return "exited"
        now, ticks = time.time(), cpu_ticks(self.proc.pid)
        if ticks is not None:
            dt = now - self.last[0]
            cpu = (ticks - self.last[1]) / TICK / dt if dt > 0 else 0
            self.last = (now, ticks)
            self.idle_streak = self.idle_streak + 1 if cpu < 0.30 else 0
            if not self.idle and now - self.t0 >= 10 and self.idle_streak >= 10:
                self.idle = True
                log("idle %s after %d s (in its observation wait)" % (self.name(), now - self.t0))
        return None

    def stop(self):
        self.proc.terminate()
        try:
            self.proc.wait(30)
        except subprocess.TimeoutExpired:
            self.proc.kill()
            self.proc.wait()
        self.fo.close()

    def outcome(self):
        """After exit: 'ok', or 'retry' / 'invalid' / 'failed'."""
        wall = time.time() - self.t0
        summ = os.path.join(self.out, "summary.json")
        valid = os.path.exists(summ) and json.load(open(summ)).get("valid") is True
        self.wall = wall
        if self.proc.returncode == 0 and valid:
            return "ok"
        self.attempts += 1
        kind = "invalid" if os.path.exists(summ) else "failed"
        log("%s %s: exit %s after %d s (try %d of 3)" % (kind.upper(), self.name(), self.proc.returncode, wall, self.attempts))
        return kind if self.attempts >= 3 else "retry"


class Heat:
    """Sustained-heat detector: 15 s above ABORT, sampled every 5 s."""

    def __init__(self):
        self.streak, self.last = 0, 0.0

    def check(self, label):
        if time.time() - self.last < 5:
            return False
        self.last = time.time()
        t = package_temp()
        self.streak = self.streak + 1 if (t is not None and t > ABORT) else 0
        if self.streak == 1:
            log("HEAT spike %.0f C during %s (abort only if sustained 15 s)" % (t, label))
        if self.streak >= 3:
            self.streak = 0
            log("HEAT abort %s: above %.0f C for 15 s (%.0f C)" % (label, ABORT, t))
            return True
        return False


def record(r, outcome, src_dir):
    run_dir = r.out
    rec = {"cell": r.c["cell"], "run": r.n, "seed": SEED, "config": r.c["config"], "params": r.c["params"],
           "experiments": r.c["experiments"], "dir": os.path.relpath(run_dir, ROOT), "outcome": outcome,
           "wall_s": round(r.wall, 1), "heat_redos": r.heat,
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
    log("done %s: %s, %d s, %s/%s completed" % (r.name(), outcome, r.wall, rec.get("completed"), rec.get("requests")))


class HeatStop(Exception):
    pass


def schedule(a, todo, threads):
    """Runs `todo` in order. Active cells one at a time; A/B idle cells overlapped if asked."""
    src_dir = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(a.bin))))
    pending_loads = []          # (cell, run_dir, n): loaded when no run is active
    heat = Heat()
    running = []                # Run objects; at most one active, at most one idle partner

    def finish(r):
        oc = r.outcome()
        if oc == "retry":
            return False
        record(r, oc, src_dir)
        if oc != "failed":
            pending_loads.append((r.c, r.out, r.n))
        return True

    def flush_loads():
        while pending_loads:
            c, d, n = pending_loads.pop(0)
            link_and_load(c, d, n, not a.no_load)

    def step():
        """One poll of every running run; handles exits, heat and redo. Returns the active run or None."""
        for r in list(running):
            if r.poll(active=not r.idle) == "exited":
                running.remove(r)
                if not finish(r):
                    r.start()
                    running.append(r)
        act = next((r for r in running if not r.idle), None)
        if act and heat.check(act.name()):
            act.stop()
            act.heat += 1
            running.remove(act)
            if act.heat > 2:
                raise HeatStop(act.name())
            cool_down("redo %s" % act.name())
            act.start()
            running.append(act)
        if not any(not r.idle for r in running):
            flush_loads()
        return act

    for c, n in todo:
        trace = ensure_trace(c["params"], False)
        overlap = a.overlap == "on" and is_idle_cell(c)
        # wait for room: no active run, and (overlap) at most one idle partner / (no overlap) nothing running
        while running and (not overlap or any(not r.idle for r in running) or len(running) >= 2
                           or not all(is_idle_cell(r.c) for r in running)):
            step()
            time.sleep(1)
        flush_loads()
        r = Run(a.bin, c, trace, n, threads)
        r.start()
        running.append(r)
        if not overlap:
            while r in running:
                step()
                time.sleep(1)
    while running:
        step()
        time.sleep(1)
    flush_loads()


def overlap_test(a, threads):
    """ADR-31: the same A cell at 1,000 subjects alone (twice) and once while another A run sits
    in its idle cleanup wait; compares measured-phase latency p50/p95/p99."""
    base = os.path.join(RES, "overlap_test")
    os.makedirs(base, exist_ok=True)
    test = {"cell": "A_s1000_v4_f5_dl5_b1_c0", "config": "A", "experiments": [],
            "params": dict(BASE, subjects=1000)}
    partner = {"cell": "A_s10000_v4_f10_dl5_b1_c0", "config": "A", "experiments": [],
               "params": dict(BASE, frac=10)}
    tt, tp = ensure_trace(test["params"], False), ensure_trace(partner["params"], False)
    heat = Heat()

    def run_alone(tag):
        r = Run(a.bin, test, tt, 1, threads, out=os.path.join(base, tag))
        r.start()
        while r.poll(True) is None:
            if heat.check(r.name()):
                r.stop()
                raise HeatStop(r.name())
            time.sleep(1)
        return r

    log("overlap test: alone_1")
    run_alone("alone_1")
    log("overlap test: partner (A, 10,000 subjects, 10% erasure) until idle, then the overlapped run")
    p = Run(a.bin, partner, tp, 1, threads, out=os.path.join(base, "partner"))
    p.start()
    while p.poll(True) is None and not p.idle:
        time.sleep(1)
    if not p.idle:
        log("overlap test: reject: the partner run never became idle (under 30%% of a core for 10 s) before it ended")
        json.dump({"decision": "reject", "reason": "partner never idle"}, open(os.path.join(base, "result.json"), "w"))
        return 4
    o = Run(a.bin, test, tt, 1, threads, out=os.path.join(base, "overlapped"))
    p_ticks0, t0 = cpu_ticks(p.proc.pid), time.time()
    o.start()
    p_cpu = []
    while o.poll(True) is None:
        if not o.idle:
            pt = cpu_ticks(p.proc.pid)
            if pt is not None and p_ticks0 is not None:
                p_cpu.append((pt - p_ticks0) / TICK / max(1e-6, time.time() - t0))
        if heat.check(o.name()):
            o.stop()
            p.stop()
            raise HeatStop(o.name())
        p.poll(False)
        time.sleep(1)
    while p.poll(False) is None:
        time.sleep(1)
    log("overlap test: alone_2")
    run_alone("alone_2")
    # compare
    import csv as _csv

    def pcts(tag):
        d = os.path.join(base, tag)
        ms = json.load(open(os.path.join(d, "summary.json")))["phase_start_us"]["measure"]
        by = {"all": []}
        for row in _csv.DictReader(open(os.path.join(d, "latency.csv"))):
            if int(row["start_us"]) < ms or row["op"] in ("advance_clock", "request_erasure"):
                continue
            v = int(row["latency_us"])
            by["all"].append(v)
            by.setdefault(row["op"], []).append(v)
        out = {}
        for k, v in by.items():
            v.sort()
            out[k] = {q: v[max(0, -(-q * len(v) // 100) - 1)] for q in (50, 95, 99)}
        return out

    A1, A2, O = pcts("alone_1"), pcts("alone_2"), pcts("overlapped")
    rows, ok = [], True
    for op in ["all"] + sorted(k for k in O if k != "all"):
        for q in (50, 95, 99):
            a1, a2, ov = A1[op][q], A2[op][q], O[op][q]
            mean = (a1 + a2) / 2
            dev = (ov - mean) / mean if mean else 0
            within = abs(dev) <= 0.03 or min(a1, a2) <= ov <= max(a1, a2)
            rows.append({"op": op, "q": q, "alone_1": a1, "alone_2": a2, "overlapped": ov,
                         "dev_vs_mean": round(dev, 4), "pass": within})
            if op == "all" and not within:
                ok = False
    res = {"decision": "adopt" if ok else "reject", "criterion": "pooled measured-phase latency p50, p95, p99 of the "
           "overlapped run within 3% of the mean of the two alone runs, or within their spread",
           "partner_cpu_during_overlapped_active_phase_cores": round(max(p_cpu), 3) if p_cpu else None,
           "rows": rows}
    json.dump(res, open(os.path.join(base, "result.json"), "w"), indent=1)
    log("overlap test: %s (pooled p50/p95/p99 %s)" % (res["decision"], [(r["q"], r["alone_1"], r["alone_2"], r["overlapped"])
                                                                       for r in rows if r["op"] == "all"]))
    return 0 if ok else 4


def main(argv):
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--only", default="E1,E2,E3,E4,E5,E6")
    ap.add_argument("--runs", type=int, default=3)
    ap.add_argument("--bin", default=os.environ.get("FL_BENCH", os.path.join(ROOT, "build", "src", "bench", "fl_bench")))
    ap.add_argument("--dry-run", action="store_true")
    ap.add_argument("--no-load", action="store_true")
    ap.add_argument("--overlap", choices=["on", "off"], default="off")
    ap.add_argument("--overlap-test", action="store_true")
    a = ap.parse_args(argv)
    threads = int(os.environ.get("FL_JOBS", "3"))
    os.makedirs(STATE, exist_ok=True)
    if a.overlap_test:
        try:
            return overlap_test(a, threads)
        except HeatStop as e:
            log("overlap test stopped for heat during %s; redo it after cooling" % e)
            return 3
    want = set(a.only.split(","))
    cells = [c for c in plan() if want & set(c["experiments"])]
    with open(os.path.join(STATE, "plan.json"), "w") as f:
        json.dump(plan(), f, indent=1)
    done = finished()
    todo = [(c, n) for c in cells for n in range(1, a.runs + 1) if (c["cell"], n) not in done]
    # CPU-active cells first, A/B idle waits last; inside each part the plan's order
    todo.sort(key=lambda x: is_idle_cell(x[0]))
    print("%d cells, %d runs selected, %d already finished, %d to run (overlap %s)" %
          (len(cells), len(cells) * a.runs, len(cells) * a.runs - len(todo), len(todo), a.overlap))
    if a.dry_run:
        for c, n in todo:
            print("  %s r%d  (%s)%s" % (c["cell"], n, ",".join(c["experiments"]), "  [idle wait]" if is_idle_cell(c) else ""))
        return 0
    try:
        schedule(a, todo, threads)
    except HeatStop as e:
        log("STOP: %s stopped for heat three times (still hot after two cool-downs); nothing recorded for it" % e)
        return 3
    log("all selected runs finished")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
