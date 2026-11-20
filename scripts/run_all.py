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
# Conditions from 2026-11-21 (user decision, ADR-32): before each run the package must be below
# READY_C and the machine idle for READY_IDLE_S (other programs under DISTURB cores on average);
# a run is aborted for heat after ABORT_S continuous seconds above ABORT; a run is disturbed when
# programs other than the benchmark used more than DISTURB of one core on average in its active phase.
READY_C, READY_IDLE_S, ABORT_S, DISTURB = 60.0, 90, 15, 0.05
HARD_STOP = {"2c": "2026-11-21 20:00"}      # ADR-33: start no 100,000-subject run that cannot finish by then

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
                if not r.get("superseded"):
                    done[(r["cell"], r["run"])] = r
    return done


def records():
    if not os.path.exists(MANIFEST):
        return []
    return [json.loads(l) for l in open(MANIFEST) if l.strip()]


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


SINGLE_AB = {"A_s10000_v4_f5_dl5_b1_c0", "B_s10000_v4_f5_dl5_b1_c0"}


DEFERRED = "deferred (future work, not part of this submission)"


def is_deferred(c):
    """ADR-33 item 4: E4 at 100,000 subjects (all configurations) is deferred; `--tier 2c` still runs C/D."""
    return c["params"]["subjects"] == 100000


def plan_status(c):
    if is_deferred(c):
        return DEFERRED
    if planned_runs(c) == 0:
        return "cut (ADR-33)"
    return "planned"


def planned_runs(c):
    """Final plan (ADR-33): every A/B erasure-burst cell is cut except the E2 5% cells, which get one run;
    the 100,000-subject cells are deferred (0 runs in this submission)."""
    if is_deferred(c):
        return 0
    if is_idle_cell(c):
        return 1 if c["cell"] in SINGLE_AB else 0
    return 3


def tier_of(c):
    """Final plan (ADR-33): tier 1 = every C/D cell below 100,000 subjects and E1 (all configs);
    tier 2ab5 = the single A and B runs at the E2 5% burst; tier 2c = C/D at 100,000 subjects;
    'cut' = the other A/B erasure-burst cells (not run)."""
    if is_idle_cell(c):
        return "2ab5" if c["cell"] in SINGLE_AB else "cut"
    if c["params"]["subjects"] == 100000:
        return "2c"
    return "1"


TICK = os.sysconf("SC_CLK_TCK")


def _stat(pid):
    try:
        f = open("/proc/%d/stat" % pid).read().rsplit(")", 1)[1].split()
        return int(f[1]), int(f[11]) + int(f[12])          # ppid, utime + stime
    except (OSError, IndexError, ValueError):
        return None


def cpu_ticks(pid):
    s = _stat(pid)
    return s[1] if s else None


def machine_task_ticks():
    """user + nice + system over all CPUs (irq, softirq, steal and idle excluded)."""
    f = open("/proc/stat").readline().split()
    return int(f[1]) + int(f[2]) + int(f[3])


class CpuMeter:
    """Per-second CPU accounting: other = machine task time - benchmark - kernel threads - this runner.
    Kernel threads (ppid 2) do the benchmark's I/O (writeback, journal) and are not 'other programs'."""

    def __init__(self, bench_pid=None):
        self.bench = bench_pid
        self.kth = {}
        self._scan()
        self.t = time.time()
        self.m = machine_task_ticks()
        self.b = cpu_ticks(bench_pid) if bench_pid else 0
        self.k = self._kticks()
        tm = os.times()
        self.s = tm.user + tm.system
        self.n = 0

    def _scan(self):
        for d in os.listdir("/proc"):
            if d.isdigit() and int(d) not in self.kth:
                st = _stat(int(d))
                if st and (st[0] == 2 or int(d) == 2):
                    self.kth[int(d)] = st[1]

    def _kticks(self):
        delta = 0
        for pid in list(self.kth):
            st = _stat(pid)
            if st is None:
                del self.kth[pid]
                continue
            delta += st[1] - self.kth[pid]
            self.kth[pid] = st[1]
        return delta

    def sample(self):
        """Returns (seconds, other_cores, bench_cores, kthread_cores, runner_cores) since the last sample."""
        self.n += 1
        if self.n % 10 == 0:
            self._scan()                          # a new kernel thread is counted from its first sample on
        now, m = time.time(), machine_task_ticks()
        b = (cpu_ticks(self.bench) if self.bench else 0)
        if b is None:
            b = self.b
        k = self._kticks()
        tm = os.times()
        s = tm.user + tm.system
        dt = max(1e-6, now - self.t)
        bench = (b - self.b) / TICK / dt
        kth = k / TICK / dt
        run = (s - self.s) / dt
        other = (m - self.m) / TICK / dt - bench - kth - run
        self.t, self.m, self.b, self.s = now, m, b, s
        return dt, other, bench, kth, run


def conditions():
    def rd(p):
        try:
            return open(p).read().strip()
        except OSError:
            return None
    nt = rd("/sys/devices/system/cpu/intel_pstate/no_turbo")
    return {"no_turbo": int(nt) if nt is not None and nt.isdigit() else nt,
            "platform_profile": rd("/sys/firmware/acpi/platform_profile")}


def wait_ready(label):
    """Package below READY_C and the machine idle (other programs under DISTURB cores on average)
    for READY_IDLE_S consecutive seconds."""
    t0 = time.time()
    meter = CpuMeter()
    win = []
    last_note = t0
    log("READY wait (%s): need package < %.0f C and %d s idle" % (label, READY_C, READY_IDLE_S))
    while True:
        time.sleep(1)
        dt, other = meter.sample()[:2]
        win.append((dt, other))
        while sum(d for d, _ in win) > READY_IDLE_S + 0.5:
            win.pop(0)
        temp = package_temp()
        span = sum(d for d, _ in win)
        avg = sum(d * o for d, o in win) / span if span else 1
        if span >= READY_IDLE_S and avg < DISTURB and (temp is None or temp < READY_C):
            log("READY after %d s: package %.0f C, other programs %.3f cores over the last %d s"
                % (time.time() - t0, temp or -1, avg, READY_IDLE_S))
            return
        if span >= READY_IDLE_S and avg >= DISTURB:
            win = []                               # not idle: restart the 90 s window
        if time.time() - last_note >= 300:
            last_note = time.time()
            log("READY still waiting (%s) after %d s: package %.0f C, other programs %.3f cores"
                % (label, time.time() - t0, temp or -1, avg))


class Run:
    """One fl_bench process: heat guard (ABORT_S continuous seconds above ABORT), CPU accounting."""

    def __init__(self, bin_, c, trace, n, threads, out=None):
        self.c, self.n, self.trace, self.bin, self.threads = c, n, trace, bin_, threads
        self.out = out or os.path.join(RES, "runs", "%s_r%d" % (c["cell"], n))
        self.heat = 0
        self.attempts = 0
        self.disturbed_tries = 0

    def name(self):
        return "%s r%d" % (self.c["cell"], self.n)

    def run(self):
        """Runs to the end. Returns 'exited' or 'hot'."""
        if os.path.exists(self.out):
            shutil.rmtree(self.out)        # leftover of an interrupted attempt (recorded runs were moved away)
        dropped = drop_caches()
        p = self.c["params"]
        cmd = ["nice", "-n", "10", self.bin, "--trace", self.trace, "--config", self.c["config"], "--out", self.out,
               "--threads", str(self.threads), "--deadline-s", str(p["deadline"]), "--budget", str(p["budget"]),
               "--coalesce", "on" if p["coalesce"] else "off"]
        if dropped:
            cmd.append("--caches-dropped")
        self.cond = conditions()
        self.temp_start = package_temp()
        log("start %s (attempt %d, page cache %s, no_turbo %s, profile %s, %.0f C)" % (
            self.name(), self.attempts + self.heat + 1, "dropped" if dropped else "not dropped: no permission",
            self.cond["no_turbo"], self.cond["platform_profile"], self.temp_start or -1))
        fo = open(os.path.join(STATE, "fl_bench.out"), "a")
        fo.write("== %s\n" % self.name())
        fo.flush()
        self.t0 = time.time()
        proc = subprocess.Popen(cmd, stdout=fo, stderr=subprocess.STDOUT)
        meter = CpuMeter(proc.pid)
        os.makedirs(os.path.join(STATE, "cpu"), exist_ok=True)
        self.cpu_file = os.path.join(STATE, "cpu", "%s_r%d_%s.csv" % (self.c["cell"], self.n,
                                                                     time.strftime("%Y%m%dT%H%M%S")))
        cf = open(self.cpu_file, "w")
        cf.write("t_s,dt_s,other_cores,bench_cores,kthread_cores,runner_cores,package_c\n")
        self.samples = []
        hot_since = None
        result = "exited"
        while proc.poll() is None:
            time.sleep(1)
            dt, other, bench, kth, run = meter.sample()
            temp = package_temp()
            t = time.time() - self.t0
            self.samples.append((t, dt, other))
            cf.write("%.1f,%.3f,%.4f,%.4f,%.4f,%.4f,%s\n" % (t, dt, other, bench, kth, run, temp))
            if temp is not None and temp > ABORT:
                if hot_since is None:
                    hot_since = time.time()
                    log("HEAT above %.0f C (%.0f C) during %s; abort if it stays there %d s" % (ABORT, temp, self.name(), ABORT_S))
                elif time.time() - hot_since >= ABORT_S:
                    log("HEAT abort %s: above %.0f C for %d s (%.0f C)" % (self.name(), ABORT, time.time() - hot_since, temp))
                    proc.terminate()
                    try:
                        proc.wait(30)
                    except subprocess.TimeoutExpired:
                        proc.kill()
                        proc.wait()
                    result = "hot"
                    break
            else:
                hot_since = None
        cf.close()
        fo.close()
        self.returncode = proc.returncode
        self.wall = time.time() - self.t0
        self.temp_end = package_temp()
        return result

    def outcome(self):
        """After exit: 'ok', or 'retry' / 'invalid' / 'failed'."""
        summ = os.path.join(self.out, "summary.json")
        valid = os.path.exists(summ) and json.load(open(summ)).get("valid") is True
        if self.returncode == 0 and valid:
            return "ok"
        self.attempts += 1
        kind = "invalid" if os.path.exists(summ) else "failed"
        log("%s %s: exit %s after %d s (try %d of 3)" % (kind.upper(), self.name(), self.returncode, self.wall, self.attempts))
        return kind if self.attempts >= 3 else "retry"

    def disturbance(self):
        """Average CPU of other programs over the active phase: the whole run, except for A/B cells with
        an erasure burst, whose active phase ends with the replay (then fl_bench only waits for T_max)."""
        end = self.wall
        summ = os.path.join(self.out, "summary.json")
        if is_idle_cell(self.c) and os.path.exists(summ):
            s = json.load(open(summ))
            end = min(self.wall, s["replay_s"] + s.get("load_flush_compact_s", 0) + 5)
        sel = [(dt, o) for t, dt, o in self.samples if t <= end + 0.5]
        span = sum(dt for dt, _ in sel)
        return (sum(dt * o for dt, o in sel) / span if span else 0.0), end


def headline(run_dir):
    sys.path.insert(0, os.path.join(ROOT, "bridge"))
    from forgetlsm_bridge import experiments as EX
    m = EX.run_metrics(run_dir)

    def op(o, q):
        return (m["ops"]["all"].get(o) or {}).get(q)
    return {"read_current_p95_us": op("read_current", "p95"), "correct_p95_us": op("correct", "p95"),
            "managed_median_us": m["managed_median_us"], "censored": m["censored"],
            "write_amplification": m["write_amplification"], "replay_s": m["replay_s"]}


def superseded_dir(cell, n):
    base = os.path.join(RES, "superseded")
    os.makedirs(base, exist_ok=True)
    k = 1
    while os.path.exists(os.path.join(base, "%s_r%d.%d" % (cell, n, k))):
        k += 1
    return os.path.join(base, "%s_r%d.%d" % (cell, n, k))


def unload(cell, n):
    """Removes a run's experiment symlinks and its catalogue rows (all experiments)."""
    labels = []
    for ln in glob.glob(os.path.join(RES, "E[1-6]", "E[1-6]_%s_r%d" % (cell, n))):
        labels.append(os.path.basename(ln))
        os.unlink(ln)
    if labels:
        sql = "DELETE FROM %s.run WHERE run_label IN (%s);" % (SCHEMA, ", ".join("'%s'" % l for l in labels))
        r = subprocess.run(["psql", "-X", "-q", "-d", "forgetlsm", "-c", sql], capture_output=True, text=True)
        if r.returncode:
            log("UNLOAD FAILED %s r%d: %s" % (cell, n, (r.stdout + r.stderr).strip()[-300:]))
    return labels


def rewrite_manifest(recs):
    tmp = MANIFEST + ".tmp"
    with open(tmp, "w") as f:
        for r in recs:
            f.write(json.dumps(r, sort_keys=True) + "\n")
    os.replace(tmp, MANIFEST)


def supersede_since(since, reason):
    """Marks every recorded run that started at or after `since` as disturbed and superseded; moves its
    files to results/superseded/, removes it from results/E*/ and from the catalogue. Nothing is deleted."""
    cut = datetime.datetime.strptime(since, "%Y-%m-%d %H:%M")
    recs = records()
    shutil.copy(MANIFEST, MANIFEST + ".before_%s" % time.strftime("%Y%m%dT%H%M%S"))
    n = 0
    for r in recs:
        if r.get("superseded"):
            continue
        started = datetime.datetime.fromisoformat(r["finished_at"]) - datetime.timedelta(seconds=r["wall_s"])
        r.setdefault("started_at", started.isoformat(timespec="seconds"))
        if started < cut:
            continue
        src = os.path.join(ROOT, r["dir"])
        if os.path.isdir(src):
            dst = superseded_dir(r["cell"], r["run"])
            shutil.move(src, dst)
            r["dir"] = os.path.relpath(dst, ROOT)
        r["unloaded"] = unload(r["cell"], r["run"])
        r.update(superseded=True, disturbed=True, disturbed_reason=reason)
        n += 1
    rewrite_manifest(recs)
    log("SUPERSEDED %d runs that started at or after %s (%s)" % (n, since, reason))
    return n


def record(r, outcome, src_dir, tier):
    rec = {"cell": r.c["cell"], "run": r.n, "seed": SEED, "config": r.c["config"], "params": r.c["params"],
           "experiments": r.c["experiments"], "dir": os.path.relpath(r.out, ROOT), "outcome": outcome,
           "wall_s": round(r.wall, 1), "heat_redos": r.heat, "tier": tier,
           "started_at": datetime.datetime.fromtimestamp(r.t0).isoformat(timespec="seconds"),
           "finished_at": datetime.datetime.now().isoformat(timespec="seconds"),
           "no_turbo": r.cond["no_turbo"], "platform_profile": r.cond["platform_profile"],
           "temp_start_c": r.temp_start, "temp_end_c": r.temp_end,
           "cpu_samples": os.path.relpath(r.cpu_file, ROOT)}
    other, end = r.disturbance()
    rec["other_cpu_cores_active"] = round(other, 4)
    rec["active_phase_s"] = round(end, 1)
    rec["disturbed"] = other > DISTURB
    man = os.path.join(r.out, "manifest.json")
    if os.path.exists(man):
        m = json.load(open(man))
        rec["commit"], rec["dirty"] = m.get("git_commit"), m.get("git_dirty")
        s = json.load(open(os.path.join(r.out, "summary.json")))
        rec["requests"], rec["completed"], rec["replay_s"] = s["requests"], s["completed"], s["replay_s"]
    else:
        rec["commit"] = git_commit(src_dir)
    if rec["disturbed"]:
        dst = superseded_dir(r.c["cell"], r.n)
        if os.path.isdir(r.out):
            shutil.move(r.out, dst)
        rec.update(dir=os.path.relpath(dst, ROOT), superseded=True,
                   disturbed_reason="other programs used %.3f cores on average in the active phase (limit %.2f)" % (other, DISTURB))
    elif outcome == "ok":
        try:
            rec["metrics"] = headline(r.out)
        except Exception as e:                     # never lose the record over a summary
            rec["metrics_error"] = str(e)[:200]
    with open(MANIFEST, "a") as f:
        f.write(json.dumps(rec, sort_keys=True) + "\n")
    log("done %s: %s%s, %d s, %s/%s completed, other programs %.3f cores" % (
        r.name(), outcome, " DISTURBED (superseded, redo at the end of the tier)" if rec["disturbed"] else "",
        r.wall, rec.get("completed"), rec.get("requests"), other))
    return rec


class HeatStop(Exception):
    pass


def est_wall(c):
    """Seconds a run of cell c is expected to take: the slowest recorded run of the same cell, else
    T_max + a replay scaled from recorded runs of the same configuration by trace length."""
    same = [r["wall_s"] for r in records() if r["cell"] == c["cell"]]
    if same:
        return max(same)
    p = c["params"]
    tf = os.path.join(RES, "traces", trace_name(p) + ".jsonl")
    lines = sum(1 for _ in open(tf)) if os.path.exists(tf) else p["subjects"] * (p["versions"] + 2) * 5   # rough, no trace yet
    per = [r["replay_s"] / max(1, sum(1 for _ in open(os.path.join(RES, "traces", trace_name(r["params"]) + ".jsonl"))))
           for r in records() if r["config"] == c["config"] and r.get("replay_s") and not r.get("superseded")
           and os.path.exists(os.path.join(RES, "traces", trace_name(r["params"]) + ".jsonl"))]
    per_line = max(per) if per else 2e-4
    return lines * per_line * 1.5 + (600 + 60 if is_idle_cell(c) else 120)


def schedule(a, todo, threads, tier):
    src_dir = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(a.bin))))
    hard = datetime.datetime.strptime(a.hard_stop, "%Y-%m-%d %H:%M") if a.hard_stop else None
    queue = list(todo)
    redo = []
    while queue or redo:
        if not queue:
            queue, redo = redo, []
            log("tier %s: redoing %d disturbed run(s) at the end of the tier" % (tier, len(queue)))
        if os.path.exists(os.path.join(STATE, "STOP")):
            os.unlink(os.path.join(STATE, "STOP"))
            log("STOP file found: stopped cleanly between runs; restart with the same command")
            return False
        c, n, tries = queue.pop(0)
        trace = ensure_trace(c["params"], False)
        if hard:
            need = est_wall(c) + READY_IDLE_S + 60
            if datetime.datetime.now() + datetime.timedelta(seconds=need) > hard:
                log("HARD STOP: %s r%d needs about %d s and cannot finish by %s; not started" % (c["cell"], n, need, a.hard_stop))
                continue
        r = Run(a.bin, c, trace, n, threads)
        r.disturbed_tries = tries
        while True:
            wait_ready(r.name())
            res = r.run()
            if res == "hot":
                r.heat += 1
                if r.heat > 2:
                    raise HeatStop(r.name())
                continue
            oc = r.outcome()
            if oc == "retry":
                continue
            break
        rec = record(r, oc, src_dir, tier)
        if rec["disturbed"]:
            if tries + 1 < 3:
                redo.append((c, n, tries + 1))
            else:
                log("DISTURBED three times: %s r%d left missing (k of 3 runs)" % (c["cell"], n))
        elif oc != "failed":
            link_and_load(c, r.out, n, not a.no_load)
    return True


def overlap_test(a, threads):
    log("the overlap test was run on 2026-11-20 (results/overlap_test/result.json); its Run API is retired")
    return 0


def measure_idle(seconds):
    m = CpuMeter()
    tot = [0, 0, 0, 0]
    for _ in range(seconds):
        time.sleep(1)
        dt, o, b, k, r = m.sample()
        tot = [tot[0] + dt, tot[1] + o * dt, tot[2] + k * dt, tot[3] + r * dt]
    print("over %.0f s: other programs %.4f cores, kernel threads %.4f, runner %.4f, package %.0f C"
          % (tot[0], tot[1] / tot[0], tot[2] / tot[0], tot[3] / tot[0], package_temp() or -1))
    return 0


def order_for(tier, cells, runs, done, recs):
    sup = {(r["cell"], r["run"]) for r in recs if r.get("superseded")}
    want = (lambda c: 3) if tier == "2c" else planned_runs      # 2c: deferred, runnable on request
    todo = [(c, n) for c in cells if tier_of(c) == tier for n in range(1, min(runs, want(c)) + 1)
            if (c["cell"], n) not in done]
    if tier == "1":       # user order of 2026-11-21 00:45: the redo of the superseded runs first (plan order:
        # E1 A-D, E2 C/D, E3 C deadline 1 s), then the never-run cells (rest of E3, E4 C/D small)
        todo.sort(key=lambda x: (x[0]["cell"], x[1]) not in sup)
    elif tier == "3-retired":     # tier 3 was cut (ADR-33); kept for the record: by what feeds the figures: E2 5% (E5, E6), E4 1 and 16 versions (E6), E2 other
        # fractions, E4 1,000 subjects, E4 100,000 subjects
        def rank(c):
            p = c["params"]
            if p["subjects"] == 100000:
                return 4
            if p["subjects"] == 1000:
                return 3
            if p["versions"] != 4:
                return 1
            return 0 if p["frac"] == 5 else 2
        todo.sort(key=lambda x: (rank(x[0]), x[0]["params"]["frac"], x[0]["params"]["versions"], x[0]["config"], x[1]))
    return [(c, n, 0) for c, n in todo]


def main(argv):
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--tier", choices=["1", "2ab5", "2c"], default="1",
                    help="1 (default): E1 and E2-E4 C/D below 100,000 subjects with the redo; 2ab5: one A and one B run "
                    "at the E2 5%% burst; 2c: C/D at 100,000 subjects, deferred (future work, not part of this submission), runnable on request. Other A/B cells: cut (ADR-33)")
    ap.add_argument("--only", default="E1,E2,E3,E4,E5,E6")
    ap.add_argument("--runs", type=int, default=3)
    ap.add_argument("--bin", default=os.environ.get("FL_BENCH", os.path.join(ROOT, "build", "src", "bench", "fl_bench")))
    ap.add_argument("--dry-run", action="store_true")
    ap.add_argument("--no-load", action="store_true")
    ap.add_argument("--overlap", choices=["off"], default="off", help="overlap was rejected by the overlap test (ADR-31)")
    ap.add_argument("--hard-stop", default=None, help="'YYYY-MM-DD HH:MM': start no run that cannot finish by then "
                    "(tier 2c default %s)" % HARD_STOP["2c"])
    ap.add_argument("--supersede-since", default=None, help="'YYYY-MM-DD HH:MM': mark runs started then or later as superseded")
    ap.add_argument("--reason", default="disturbed")
    ap.add_argument("--measure-idle", type=int, default=0)
    a = ap.parse_args(argv)
    if not a.hard_stop:
        a.hard_stop = HARD_STOP.get(a.tier)
    threads = int(os.environ.get("FL_JOBS", "3"))
    os.makedirs(STATE, exist_ok=True)
    if a.measure_idle:
        return measure_idle(a.measure_idle)
    if a.supersede_since:
        supersede_since(a.supersede_since, a.reason)
        return 0
    want = set(a.only.split(","))
    cells = [c for c in plan() if want & set(c["experiments"])]
    full = plan()
    for c in full:
        c["runs_planned"], c["tier"], c["status"] = planned_runs(c), tier_of(c), plan_status(c)
    with open(os.path.join(STATE, "plan.json"), "w") as f:
        json.dump(full, f, indent=1)
    todo = order_for(a.tier, cells, a.runs, finished(), records())
    print("tier %s: %d runs to run (hard stop %s)" % (a.tier, len(todo), a.hard_stop or "none"))
    if a.dry_run:
        for c, n, _ in todo:
            print("  %s r%d  (%s)" % (c["cell"], n, ",".join(c["experiments"])))
        return 0
    log("tier %s started: %d runs (conditions: < %.0f C and %d s idle before each run; heat abort after %d s above %.0f C; "
        "disturbed above %.2f cores of other programs)" % (a.tier, len(todo), READY_C, READY_IDLE_S, ABORT_S, ABORT, DISTURB))
    try:
        complete = schedule(a, todo, threads, a.tier)
    except HeatStop as e:
        log("STOP: %s stopped for heat three times; nothing recorded for it" % e)
        return 3
    if complete:
        log("tier %s finished; the schedule stops here and waits for the user" % a.tier)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
