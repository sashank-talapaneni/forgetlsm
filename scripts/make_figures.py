#!/usr/bin/env python3
"""Figures F1-F8 and the two analysis tables of docs/evaluation.md section 5, from the runs
scripts/run_all.py wrote (results/E1 ... results/E6) and the PostgreSQL catalogue.

  python3 scripts/make_figures.py [--out docs/report] [--db forgetlsm] [--no-sql]

Writes docs/report/figures/F1.svg ... F8.svg (standard library only: hand-written SVG, no
plotting package), docs/report/tables/overhead.md and erasure.md (from the run files, with the
same medians as the Results screen: bridge/forgetlsm_bridge/experiments.py), and
docs/report/tables/sql_tables.txt (the catalogue views of analysis/experiment_views.sql run
through psql). Every figure carries its label: experiment, subjects, configurations, seed,
commit and runs per cell. Censored values (fewer than half of the erasures completed by T_max)
are drawn as "> T_max" and never as a number.
"""
import argparse
import csv
import json
import math
import os
import subprocess
import sys
from statistics import median

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "bridge"))
from forgetlsm_bridge import experiments as EX  # noqa: E402

RES = os.path.join(ROOT, "results")
CFG_COLOR = {"A": "#5b6b7d", "B": "#7a4fe0", "C": "#b26b00", "D": "#0a7a70"}
CFG_TEXT = {"A": "A: encryption off, background cleanup", "B": "B: encryption on, background cleanup",
            "C": "C: encryption off, prioritized cleanup", "D": "D: encryption on, prioritized cleanup"}
FONT = "IBM Plex Sans, Helvetica, Arial, sans-serif"


# ---------------------------------------------------------------- formatting
def fmt_us(v):
    if v is None:
        return "—"
    if v < 1000:
        return "%d µs" % round(v)
    if v < 1e6:
        return "%.*f ms" % (2 if v < 1e4 else 1, v / 1000)
    return "%.*f s" % (2 if v < 1e7 else 1, v / 1e6)


def fmt_tick_us(v):
    if v < 1000:
        return "%g µs" % v
    if v < 1e6:
        return "%g ms" % (v / 1000)
    return "%g s" % (v / 1e6)


def esc(s):
    return str(s).replace("&", "&amp;").replace("<", "&lt;").replace(">", "&gt;")


def agg_text(a, unit="us"):
    if not a:
        return "—"
    if a["over_tmax"] and a["runs"] == 1:
        return "1 run, pending at the timeout"      # ADR-33 item 3
    if a["over_tmax"]:
        return "> T_max (%d of %d runs censored)" % (a["runs_over_tmax"], a["runs"])
    if a["median"] is None:
        return "—"
    f = fmt_us if unit == "us" else (lambda v: "%.2f" % v if unit == "ratio" else "%d%%" % round(v * 100))
    m = f(a["median"])
    if a["runs"] > 1 and a["min"] is not None and a["max"] is not None and a["min"] != a["max"]:
        return "%s (%s–%s)" % (m, f(a["min"]), f(a["max"]))
    return m


# ---------------------------------------------------------------- SVG
class Svg:
    def __init__(self, w, h, title, label):
        self.w, self.h, self.parts = w, h, []
        self.text(16, 26, title, size=17, weight=600)
        self.text(16, 46, label, size=11.5, color="#4a5563", mono=True)
        self.parts.append('<defs><pattern id="hatch" width="6" height="6" patternUnits="userSpaceOnUse" '
                          'patternTransform="rotate(45)"><rect width="6" height="6" fill="#fde8e8"/>'
                          '<line x1="0" y1="0" x2="0" y2="6" stroke="#c62828" stroke-width="2"/></pattern></defs>')

    def text(self, x, y, s, size=12, color="#1f2933", anchor="start", weight=400, mono=False, rotate=None):
        fam = "IBM Plex Mono, Menlo, monospace" if mono else FONT
        tr = ' transform="rotate(%d %.1f %.1f)"' % (rotate, x, y) if rotate else ""
        self.parts.append('<text x="%.1f" y="%.1f" font-family="%s" font-size="%s" fill="%s" text-anchor="%s" '
                          'font-weight="%d"%s>%s</text>' % (x, y, fam, size, color, anchor, weight, tr, esc(s)))

    def line(self, x1, y1, x2, y2, color="#9aa5b1", width=1, dash=None):
        d = ' stroke-dasharray="%s"' % dash if dash else ""
        self.parts.append('<line x1="%.1f" y1="%.1f" x2="%.1f" y2="%.1f" stroke="%s" stroke-width="%s"%s/>'
                          % (x1, y1, x2, y2, color, width, d))

    def rect(self, x, y, w, h, fill, stroke="none"):
        self.parts.append('<rect x="%.1f" y="%.1f" width="%.1f" height="%.1f" fill="%s" stroke="%s"/>'
                          % (x, y, max(0, w), max(0, h), fill, stroke))

    def poly(self, pts, color, width=2, dash=None):
        d = ' stroke-dasharray="%s"' % dash if dash else ""
        self.parts.append('<polyline fill="none" stroke="%s" stroke-width="%s"%s points="%s"/>'
                          % (color, width, d, " ".join("%.1f,%.1f" % p for p in pts)))

    def circle(self, x, y, r, color):
        self.parts.append('<circle cx="%.1f" cy="%.1f" r="%s" fill="%s"/>' % (x, y, r, color))

    def legend(self, x, y, items, dash_items=()):
        for i, (lab, col) in enumerate(items):
            yy = y + i * 17
            self.rect(x, yy - 9, 12, 10, col)
            self.text(x + 18, yy, lab, size=11.5)
        for j, (lab, dash) in enumerate(dash_items):
            yy = y + (len(items) + j) * 17
            self.line(x, yy - 4, x + 14, yy - 4, "#1f2933", 2, dash)
            self.text(x + 18, yy, lab, size=11.5)

    def save(self, path):
        with open(path, "w") as f:
            f.write('<svg xmlns="http://www.w3.org/2000/svg" width="%d" height="%d" viewBox="0 0 %d %d">'
                    '<rect width="100%%" height="100%%" fill="#ffffff"/>%s</svg>\n'
                    % (self.w, self.h, self.w, self.h, "".join(self.parts)))


class Axis:
    """y axis: log (latency) or linear from 0."""

    def __init__(self, vals, top, bottom, log, unit="us", force_hi=None):
        vals = [v for v in vals if v is not None and v > 0]
        hi = max(vals + ([force_hi] if force_hi else []) + [1e-9])
        lo = min(vals) if vals else 1
        self.log, self.top, self.bottom, self.unit = log and hi / max(lo, 1e-9) > 20, top, bottom, unit
        if self.log:
            self.lo = 10 ** math.floor(math.log10(max(1, lo)))
            self.hi = 10 ** math.ceil(math.log10(max(hi, self.lo * 10)))
            self.ticks = [10 ** k for k in range(int(round(math.log10(self.lo))), int(round(math.log10(self.hi))) + 1)]
        else:
            step = nice_step(hi / 5)
            self.lo, self.hi = 0, step * math.ceil(hi / step)
            self.ticks = [step * i for i in range(int(round(self.hi / step)) + 1)]

    def y(self, v):
        if self.log:
            v = max(self.lo, min(self.hi, v))
            f = (math.log10(v) - math.log10(self.lo)) / (math.log10(self.hi) - math.log10(self.lo))
        else:
            f = (v - self.lo) / ((self.hi - self.lo) or 1)
        return self.bottom - f * (self.bottom - self.top)

    def label(self, v):
        if self.unit == "us":
            return fmt_tick_us(v)
        if self.unit == "pct":
            return "%g%%" % (v * 100)
        return "%g" % v

    def draw(self, s, x0, x1, title=None):
        for t in self.ticks:
            yy = self.y(t)
            s.line(x0, yy, x1, yy, "#e4e7eb", 1)
            s.text(x0 - 6, yy + 4, self.label(t), size=11, color="#52606d", anchor="end", mono=True)
        if title:
            s.text(14, (self.top + self.bottom) / 2, title, size=11.5, color="#52606d", anchor="middle", rotate=-90)


def nice_step(x):
    if x <= 0:
        return 1
    e = 10 ** math.floor(math.log10(x))
    for m in (1, 2, 2.5, 5, 10):
        if m * e >= x:
            return m * e
    return 10 * e


def bars(s, ax, x0, x1, groups, unit="us"):
    """groups: [(label, [(config, agg)])]; whisker = min-max; censored = hatched to the top."""
    n = sum(len(b) for _, b in groups)
    gap = 22
    bw = max(5, min(40, (x1 - x0 - gap * len(groups)) / max(1, n)))
    x = x0 + gap / 2
    for lab, bs in groups:
        gx = x
        for cfg, a in bs:
            if a and a.get("over_tmax"):
                s.rect(x + 1, ax.top, bw - 2, ax.bottom - ax.top, "url(#hatch)", CFG_COLOR[cfg])
                s.text(x + bw / 2, ax.top - 4, "1 run, pending" if a.get("runs") == 1 else "> T_max",
                       size=9.5, color="#c62828", anchor="middle")
            elif a and a.get("median") is not None:
                yy = ax.y(a["median"])
                s.rect(x + 1, yy, bw - 2, ax.bottom - yy, CFG_COLOR[cfg])
                if a.get("min") is not None and a.get("max") is not None and a["runs"] > 1:
                    cx = x + bw / 2
                    s.line(cx, ax.y(a["min"]), cx, ax.y(a["max"]), "#1f2933", 1.4)
                    s.line(cx - 4, ax.y(a["min"]), cx + 4, ax.y(a["min"]), "#1f2933", 1.4)
                    s.line(cx - 4, ax.y(a["max"]), cx + 4, ax.y(a["max"]), "#1f2933", 1.4)
            else:
                s.text(x + bw / 2, ax.bottom - 4, "—", size=10, color="#7b8794", anchor="middle")
            s.text(x + bw / 2, ax.bottom + 14, cfg, size=10.5, color="#52606d", anchor="middle", mono=True)
            x += bw
        s.text(gx + (x - gx) / 2, ax.bottom + 30, lab, size=11.5, anchor="middle")
        x += gap


# ---------------------------------------------------------------- data
def load_cells(exp):
    d = os.path.join(RES, exp)
    if not os.path.isdir(d):
        return []
    return EX.cells(d, exp)["cells"]


def caption(exp, cells):
    if not cells:
        return "%s · no runs" % exp
    subj = sorted({c["params"]["subjects"] for c in cells})
    cfgs = sorted({c["params"]["config"] for c in cells})
    seeds = sorted({c["label"]["seed"] for c in cells})
    commits = sorted({x[:7] for c in cells for x in c["commits"]})
    runs = sorted({len(c["runs"]) for c in cells})
    return "%s · %s subjects · configs %s · seed %s · commit %s · %s runs per cell, median (min–max)" % (
        exp, " / ".join("{:,}".format(x) for x in subj), ", ".join(cfgs), ", ".join(map(str, seeds)),
        ", ".join(commits), "–".join(map(str, runs)))


def cell_at(cells, cfg, **p):
    for c in cells:
        if c["params"]["config"] == cfg and all(c["params"][k] == v for k, v in p.items()):
            return c
    return None


def g(c, key):
    return c["agg"].get(key) if c else None


def empty(path, title, exp):
    s = Svg(760, 140, title, "%s · no measured runs yet (scripts/run_all.sh)" % exp)
    s.text(16, 90, "No runs: this figure is drawn only from measured runs.", size=13, color="#7b8794")
    s.save(path)


# ---------------------------------------------------------------- figures
def f1(out):
    cells = load_cells("E1")
    if not cells:
        return empty(out, "F1 · Operation latency by configuration (E1)", "E1")
    metrics = [("read_current", "p50"), ("read_current", "p95"), ("read_current", "p99"), ("correct", "p50"),
               ("correct", "p95"), ("correct", "p99"), ("read_valid_at", "p95"), ("read_known_at", "p95"),
               ("read_bitemporal", "p95")]
    groups = [("%s %s" % (op, q), [(cfg, g(cell_at(cells, cfg), "all.%s.%s" % (op, q))) for cfg in "ABCD"])
              for op, q in metrics]
    vals = [a[k] for _, bs in groups for _, a in bs if a for k in ("median", "min", "max") if a[k]]
    s = Svg(1100, 470, "F1 · Read, write and historical-query latency by configuration (E1, no erasure)", caption("E1", cells))
    ax = Axis(vals, 70, 380, log=True)
    ax.draw(s, 70, 1080, "latency, measured phase")
    bars(s, ax, 72, 1080, groups)
    s.legend(80, 440, [(CFG_TEXT[c], CFG_COLOR[c]) for c in "AB"])
    s.legend(480, 440, [(CFG_TEXT[c], CFG_COLOR[c]) for c in "CD"])
    s.save(out)


def f2(out):
    """CDF of managed-file latency at 5% erasure, pooled over the runs; censored requests never arrive."""
    cells = [c for c in load_cells("E2") if c["params"]["erasure_pct"] == 5]
    if not cells:
        return empty(out, "F2 · CDF of managed-file erasure latency at 5% (E2)", "E2")
    s = Svg(900, 470, "F2 · Managed-file erasure latency at 5% erasure: share of requests clean by time t (E2)",
            caption("E2 (5%)", cells))
    curves, allv, notes = {}, [], []
    tmax = 600.0
    for c in cells:
        lat, total = [], 0
        for r in c["runs"]:
            d = os.path.join(RES, "E2", r["name"])
            tmax = r["tmax_s"]
            with open(os.path.join(d, "erasure_timeline.csv")) as f:
                for row in csv.DictReader(f):
                    total += 1
                    if row["t_clean"] and row["t_authorized"]:
                        lat.append(int(row["t_clean"]) - int(row["t_authorized"]))
        lat.sort()
        curves[c["params"]["config"]] = (lat, total)
        allv += lat
        notes.append("%s: %s of %s requests clean by T_max" % (c["params"]["config"], "{:,}".format(len(lat)), "{:,}".format(total)))
    lo = 10 ** math.floor(math.log10(max(1, min(allv)))) if allv else 1e3
    hi = tmax * 1e6
    X0, X1, Y0, Y1 = 80, 860, 70, 370

    def xf(v):
        return X0 + (math.log10(max(lo, v)) - math.log10(lo)) / (math.log10(hi) - math.log10(lo)) * (X1 - X0)

    def yf(p):
        return Y1 - p * (Y1 - Y0)
    k = int(math.log10(lo))
    while 10 ** k <= hi:
        s.line(xf(10 ** k), Y0, xf(10 ** k), Y1, "#e4e7eb")
        s.text(xf(10 ** k), Y1 + 16, fmt_tick_us(10 ** k), size=11, color="#52606d", anchor="middle", mono=True)
        k += 1
    for p in (0, 0.25, 0.5, 0.75, 1):
        s.line(X0, yf(p), X1, yf(p), "#e4e7eb")
        s.text(X0 - 6, yf(p) + 4, "%d%%" % (p * 100), size=11, color="#52606d", anchor="end", mono=True)
    s.line(xf(hi), Y0, xf(hi), Y1, "#c62828", 1.5, "4 3")
    s.text(xf(hi) - 4, Y0 + 12, "T_max", size=10.5, color="#c62828", anchor="end")
    for cfg, (lat, total) in sorted(curves.items()):
        if not lat:
            continue
        pts = [(xf(lat[0]), yf(0))]
        for i, v in enumerate(lat):
            pts += [(xf(v), yf(i / total)), (xf(v), yf((i + 1) / total))]
        pts.append((xf(hi), yf(len(lat) / total)))
        s.poly(pts, CFG_COLOR[cfg])
    s.text((X0 + X1) / 2, Y1 + 34, "t_clean − t_authorized (log scale); a censored request never reaches the curve",
           size=11.5, color="#52606d", anchor="middle")
    s.text(14, (Y0 + Y1) / 2, "share of requests clean", size=11.5, color="#52606d", anchor="middle", rotate=-90)
    s.legend(90, 425, [(CFG_TEXT[c] + "  (" + n.split(": ", 1)[1] + ")", CFG_COLOR[c])
                       for c, n in zip(sorted(curves), sorted(notes))][:2])
    s.legend(490, 425, [(CFG_TEXT[c] + "  (" + n.split(": ", 1)[1] + ")", CFG_COLOR[c])
                        for c, n in zip(sorted(curves), sorted(notes))][2:])
    s.save(out)


def line_chart(s, X0, X1, ax, xs, xlabels, series, log_x=False):
    """series: [(cfg, [(x, agg)])]; censored points drawn as a red '>' mark at the top."""
    def xf(v):
        i = xs.index(v)
        return X0 + (i + 0.5) / len(xs) * (X1 - X0)
    for v, lab in zip(xs, xlabels):
        s.text(xf(v), ax.bottom + 16, lab, size=11.5, anchor="middle")
    for cfg, pts in series:
        good = [(xf(x), ax.y(a["median"])) for x, a in pts if a and not a["over_tmax"] and a["median"] is not None]
        if len(good) > 1:
            s.poly(good, CFG_COLOR[cfg])
        for x, a in pts:
            if not a:
                continue
            if a["over_tmax"]:
                s.text(xf(x), ax.top + 4, "▲", size=12, color=CFG_COLOR[cfg], anchor="middle")
                continue
            if a["median"] is None:
                continue
            cx, cy = xf(x), ax.y(a["median"])
            s.circle(cx, cy, 3.5, CFG_COLOR[cfg])
            if a["min"] is not None and a["max"] is not None and a["runs"] > 1:
                s.line(cx, ax.y(a["min"]), cx, ax.y(a["max"]), CFG_COLOR[cfg], 1.2)


def f3(out):
    cells = load_cells("E2")
    if not cells:
        return empty(out, "F3 · Managed-file latency vs erasure fraction (E2)", "E2")
    fr = sorted({c["params"]["erasure_pct"] for c in cells})
    series = [(cfg, [(f, g(cell_at(cells, cfg, erasure_pct=f), "managed_median_us")) for f in fr]) for cfg in "ABCD"]
    vals = [a[k] for _, ps in series for _, a in ps if a and not a["over_tmax"] for k in ("median", "min", "max") if a[k]]
    s = Svg(900, 460, "F3 · Managed-file erasure latency (median of completed) vs erasure fraction (E2)", caption("E2", cells))
    ax = Axis(vals or [1e6], 80, 370, log=True, force_hi=600e6)
    ax.draw(s, 80, 870, "t_clean − t_authorized")
    line_chart(s, 80, 870, ax, fr, ["%g%%" % f for f in fr], series)
    s.text(475, 404, "▲ at the top: censored (fewer than half of the requests clean by T_max = 600 s), no number; A and B: 1 run, pending at the timeout",
           size=11, color="#c62828", anchor="middle")
    s.legend(90, 425, [(CFG_TEXT[c], CFG_COLOR[c]) for c in "AB"])
    s.legend(490, 425, [(CFG_TEXT[c], CFG_COLOR[c]) for c in "CD"])
    s.save(out)


E3_SETTINGS = [("default (5 s, B 1, off)", {}), ("deadline 1 s", {"deadline_s": 1}), ("deadline 30 s", {"deadline_s": 30}),
               ("budget 2", {"budget": 2}), ("budget 4", {"budget": 4}), ("coalescing on", {"coalesce": True})]


def e3_cell(cells, cfg, over):
    p = dict(deadline_s=5, budget=1, coalesce=False)
    p.update(over)
    return cell_at(cells, cfg, **p)


def f4(out):
    cells = load_cells("E3")
    if not cells:
        return empty(out, "F4 · Cleanup deadline, budget and coalescing (E3)", "E3")
    s = Svg(1100, 760, "F4 · Managed-file latency and foreground p95 vs deadline, budget and coalescing (E3, C and D)",
            caption("E3", cells))
    for k, (key, title) in enumerate([("managed_median_us", "managed-file latency (median of completed)"),
                                      ("burst.read_current.p95", "read_current p95 during the burst")]):
        top = 80 + k * 330
        groups = [(lab, [(cfg, g(e3_cell(cells, cfg, ov), key)) for cfg in "CD"]) for lab, ov in E3_SETTINGS]
        vals = [a[x] for _, bs in groups for _, a in bs if a and not a["over_tmax"] for x in ("median", "min", "max") if a[x]]
        ax = Axis(vals or [1], top, top + 230, log=True)
        s.text(80, top - 12, title, size=12.5, weight=600)
        ax.draw(s, 80, 1080)
        bars(s, ax, 82, 1080, groups)
    s.legend(90, 730, [(CFG_TEXT[c], CFG_COLOR[c]) for c in "C"])
    s.legend(490, 730, [(CFG_TEXT[c], CFG_COLOR[c]) for c in "D"])
    s.save(out)


def space_ratio(run_dir):
    st = json.load(open(os.path.join(run_dir, "statistics.json")))
    fb = st.get("files_by_type", {})
    disk = fb.get("sst", {}).get("bytes", 0) + fb.get("wal", {}).get("bytes", 0)
    return disk / st["logical_bytes_written"] if st.get("logical_bytes_written") else None


def space_agg(exp, c):
    vals = [space_ratio(os.path.join(RES, exp, r["name"])) for r in c["runs"]] if c else []
    vals = [v for v in vals if v is not None]
    if not vals:
        return None
    return {"median": median(vals), "min": min(vals), "max": max(vals), "over_tmax": False, "runs": len(vals), "runs_over_tmax": 0}


def f5(out):
    e1, e2 = load_cells("E1"), [c for c in load_cells("E2") if c["params"]["erasure_pct"] == 5]
    if not e1 and not e2:
        return empty(out, "F5 · Write and space amplification (E1, E2)", "E1, E2")
    s = Svg(1000, 720, "F5 · Write amplification and on-disk bytes per logical byte, by configuration (E1, E2 at 5%)",
            caption("E1 + E2 (5%)", e1 + e2))
    for k, title in enumerate(["write amplification = (WAL + flush + compaction bytes written) / logical bytes",
                               "on-disk bytes (SST + WAL) at the end of observation / logical bytes written*"]):
        top = 80 + k * 300
        if k == 0:
            groups = [("E1, no erasure", [(cfg, g(cell_at(e1, cfg), "write_amplification")) for cfg in "ABCD"]),
                      ("E2, 5% erasure burst", [(cfg, g(cell_at(e2, cfg), "write_amplification")) for cfg in "ABCD"])]
        else:
            groups = [("E1, no erasure", [(cfg, space_agg("E1", cell_at(e1, cfg))) for cfg in "ABCD"]),
                      ("E2, 5% erasure burst", [(cfg, space_agg("E2", cell_at(e2, cfg))) for cfg in "ABCD"])]
        vals = [a[x] for _, bs in groups for _, a in bs if a for x in ("median", "min", "max") if a[x]]
        ax = Axis(vals or [1], top, top + 210, log=False, unit="ratio")
        s.text(80, top - 12, title, size=12.5, weight=600)
        ax.draw(s, 80, 980)
        bars(s, ax, 82, 980, groups, unit="ratio")
    s.text(16, 668, "* Not the spec's space amplification: its denominator (live, non-erased version bytes) and the burst-start "
           "sample are not recorded by fl_bench (ADR-18 item 5, ADR-31).", size=10.5, color="#7b8794")
    s.legend(90, 692, [(CFG_TEXT[c], CFG_COLOR[c]) for c in "AB"])
    s.legend(490, 692, [(CFG_TEXT[c], CFG_COLOR[c]) for c in "CD"])
    s.save(out)


def f6(out):
    cells = [c for c in load_cells("E5") if c["params"]["erasure_pct"] > 0]
    base = [c for c in load_cells("E5") if c["params"]["erasure_pct"] == 0]
    if not cells:
        return empty(out, "F6 · Foreground p95 per second around the burst (E5)", "E5")
    s = Svg(1000, 760, "F6 · Foreground p95 per 1-second window around the 5% erasure burst (E5)", caption("E5", cells + base))
    for k, (field, title, bkey) in enumerate([("read_current_p95", "read_current p95", "all.read_current.p95"),
                                              ("correct_p95", "correct p95", "all.correct.p95")]):
        top = 80 + k * 320
        pts = {c["params"]["config"]: [(p["t"], p[field]) for p in c["series"] if p[field]] for c in cells}
        vals = [v for ps in pts.values() for _, v in ps]
        ax = Axis(vals or [1], top, top + 230, log=True)
        s.text(80, top - 12, title + " (dashed: the same configuration without a burst, E1 cells, whole measured phase)",
               size=12.5, weight=600)
        ax.draw(s, 80, 980)
        ts = [t for ps in pts.values() for t, _ in ps] or [0]
        t0, t1 = min(ts), max(ts)

        def xf(t):
            return 80 + (t - t0) / ((t1 - t0) or 1) * 900
        for t in range(int(math.ceil(t0 / 10) * 10), int(t1) + 1, 10):
            s.text(xf(t), top + 246, "%d s" % t, size=11, color="#52606d", anchor="middle", mono=True)
        s.line(xf(0), top, xf(0), top + 230, "#c62828", 1.2, "4 3")
        s.text(xf(0) + 4, top + 12, "first erasure request", size=10.5, color="#c62828")
        for cfg, ps in sorted(pts.items()):
            s.poly([(xf(t), ax.y(v)) for t, v in ps], CFG_COLOR[cfg], 1.8)
            b = g(cell_at(base, cfg), bkey)
            if b and b["median"]:
                s.line(80, ax.y(b["median"]), 980, ax.y(b["median"]), CFG_COLOR[cfg], 1.2, "6 4")
    s.legend(90, 712, [(CFG_TEXT[c], CFG_COLOR[c]) for c in "AB"])
    s.legend(490, 712, [(CFG_TEXT[c], CFG_COLOR[c]) for c in "CD"])
    s.save(out)


def f7(out):
    cells = load_cells("E6")
    if not cells:
        return empty(out, "F7 · Historical-query latency vs versions per record (E6)", "E6")
    vs = sorted({c["params"]["versions"] for c in cells})
    s = Svg(1100, 520, "F7 · Historical-query p95 vs versions per record, before and after the burst (E6)", caption("E6", cells))
    ops = ["read_valid_at", "read_known_at", "read_bitemporal"]
    W = 330
    allv = [g(c, "%s.%s.p95" % (w, op))["median"] for c in cells for op in ops for w in ("baseline", "after", "burst")
            if g(c, "%s.%s.p95" % (w, op)) and g(c, "%s.%s.p95" % (w, op))["median"]]
    ax = Axis(allv or [1], 90, 400, log=True)
    for i, op in enumerate(ops):
        x0 = 90 + i * (W + 20)
        s.text(x0, 78, op + " p95", size=12.5, weight=600)
        ax.draw(s, x0, x0 + W)
        for cfg in "ABCD":
            for w, dash in (("baseline", None), ("after", "5 4")):
                pts = []
                for j, v in enumerate(vs):
                    c = cell_at(cells, cfg, versions=v)
                    a = g(c, "%s.%s.p95" % (w, op))
                    if (not a or a["median"] is None) and w == "after":
                        a = g(c, "burst.%s.p95" % op)        # A, B: erasures never all completed, so no after window
                    if a and a["median"]:
                        pts.append((x0 + (j + 0.5) / len(vs) * W, ax.y(a["median"])))
                if len(pts) > 1:
                    s.poly(pts, CFG_COLOR[cfg], 1.8, dash)
        for j, v in enumerate(vs):
            s.text(x0 + (j + 0.5) / len(vs) * W, 418, "%d version%s" % (v, "" if v == 1 else "s"), size=11, anchor="middle")
    s.text(16, 446, "Solid: before the burst. Dashed: after the last request is clean (C, D); for A and B, whose erasures never "
           "all complete, the window from the first request to the end of the measured phase.", size=10.5, color="#52606d")
    s.legend(90, 476, [(CFG_TEXT[c], CFG_COLOR[c]) for c in "AB"])
    s.legend(490, 476, [(CFG_TEXT[c], CFG_COLOR[c]) for c in "CD"])
    s.save(out)


def f8(out):
    cells = load_cells("E4")
    if not cells:
        return empty(out, "F8 · Metrics vs subjects and versions per record (E4)", "E4")
    s = Svg(1200, 860, "F8 · Metrics vs subject count and versions per record (E4)", caption("E4", cells))
    metrics = [("all.read_current.p95", "read_current p95", "us", True), ("all.correct.p95", "correct p95", "us", True),
               ("managed_median_us", "managed-file latency (median of completed)", "us", True),
               ("write_amplification", "write amplification", "ratio", False)]
    # 100,000 subjects: deferred (future work, not part of this submission; ADR-33), so not on the axis
    for col, (factor, xs, fixed) in enumerate([("subjects", [1000, 10000], {"versions": 4}),
                                               ("versions", [1, 4, 16], {"subjects": 10000})]):
        for row, (key, title, unit, log) in enumerate(metrics):
            x0, top = 90 + col * 560, 80 + row * 190
            series = [(cfg, [(x, g(cell_at(cells, cfg, **dict(fixed, **{factor: x})), key)) for x in xs]) for cfg in "ABCD"]
            vals = [a[k] for _, ps in series for _, a in ps if a and not a["over_tmax"] for k in ("median", "min", "max") if a[k]]
            ax = Axis(vals or [1], top + 14, top + 130, log=log, unit=unit, force_hi=600e6 if key == "managed_median_us" else None)
            s.text(x0, top + 4, "%s vs %s" % (title, factor), size=12, weight=600)
            ax.draw(s, x0, x0 + 480)
            line_chart(s, x0, x0 + 480, ax, xs, ["{:,}".format(x) for x in xs], series)
    s.text(16, 830, "▲ at the top: censored (fewer than half of the requests clean by T_max), no number; A and B: 1 run, pending at the timeout. "
           "100,000 subjects: deferred (future work, not part of this submission; ADR-33).", size=10.5, color="#c62828")
    s.legend(90, 846, [(CFG_TEXT[c], CFG_COLOR[c]) for c in "A"])
    s.legend(370, 846, [(CFG_TEXT[c], CFG_COLOR[c]) for c in "B"])
    s.legend(650, 846, [(CFG_TEXT[c], CFG_COLOR[c]) for c in "C"])
    s.legend(930, 846, [(CFG_TEXT[c], CFG_COLOR[c]) for c in "D"])
    s.save(out)


# ---------------------------------------------------------------- tables
def overhead_table():
    cells = load_cells("E1")
    lines = ["# Overhead table (E1: no erasure in the measured phase)", "", caption("E1", cells), "",
             "Each ratio is a run of B, C or D divided by the median of A's runs; median and min–max over that "
             "configuration's runs. Latencies are nearest-rank percentiles over the measured phase.", "",
             "| Metric | A (absolute) | B / A | C / A | D / A |", "|---|---|---|---|---|"]
    keys = [("all.read_current.p50", "read_current median"), ("all.read_current.p95", "read_current p95"),
            ("all.read_current.p99", "read_current p99"), ("all.correct.p50", "correct median"),
            ("all.correct.p95", "correct p95"), ("all.correct.p99", "correct p99"),
            ("all.read_valid_at.p95", "read_valid_at p95"), ("all.read_known_at.p95", "read_known_at p95"),
            ("all.read_bitemporal.p95", "read_bitemporal p95"), ("write_amplification", "write amplification"),
            ("replay_s", "replay time")]
    runs = {}
    for c in cells:
        rs = []
        for r in c["runs"]:
            m = EX.run_metrics(os.path.join(RES, "E1", r["name"]))
            rs.append(m)
        runs[c["params"]["config"]] = rs

    def val(m, key):
        if key in ("write_amplification", "replay_s"):
            return m[key]
        w, op, q = key.split(".")
        return (m["ops"][w][op] or {}).get(q)
    for key, lab in keys:
        a_vals = [val(m, key) for m in runs.get("A", []) if val(m, key) is not None]
        if not a_vals:
            continue
        am = median(a_vals)
        row = ["%s" % lab, (fmt_us(am) if key.startswith("all.") else ("%.2f" % am if key == "write_amplification" else "%.1f s" % am))]
        for cfg in "BCD":
            r = [val(m, key) / am for m in runs.get(cfg, []) if val(m, key) is not None and am]
            row.append("%.2f (%.2f–%.2f)" % (median(r), min(r), max(r)) if r else "—")
        lines.append("| " + " | ".join(row) + " |")
    return "\n".join(lines) + "\n"


def erasure_table():
    cells = [c for c in load_cells("E2") if c["params"]["erasure_pct"] == 5]
    lines = ["# Erasure table (E2, 5% of subjects erased in one burst)", "", caption("E2 (5%)", cells), "",
             "Medians of the per-run statistics with min–max. Managed-file latency is over completed requests; a run with "
             "fewer than half its requests clean by T_max (600 s) is censored and shown as \"> T_max\", never a number. "
             "Foreground p95 change = read_current p95 during the burst / before it.", "",
             "| Config | Erasures completed by T_max | Block latency | Access-removal latency | Managed-file latency "
             "| Write amplification | read_current p95 change |", "|---|---|---|---|---|---|---|"]
    for cfg in "ABCD":
        c = cell_at(cells, cfg)
        if not c:
            continue
        ch = []
        for r in c["runs"]:
            m = EX.run_metrics(os.path.join(RES, "E2", r["name"]))
            b, u = (m["ops"]["baseline"]["read_current"] or {}).get("p95"), (m["ops"]["burst"]["read_current"] or {}).get("p95")
            if b and u:
                ch.append(u / b)
        lines.append("| %s | %s | %s | %s | %s | %s | %s |" % (
            CFG_TEXT[cfg], ", ".join("%s/%s" % ("{:,}".format(r["completed"]), "{:,}".format(r["requests"])) for r in c["runs"]),
            agg_text(g(c, "block_median_us")), agg_text(g(c, "access_median_us")), agg_text(g(c, "managed_median_us")),
            agg_text(g(c, "write_amplification"), "ratio"),
            "%.2f× (%.2f–%.2f)" % (median(ch), min(ch), max(ch)) if ch else "—"))
    return "\n".join(lines) + "\n"


def sql_tables(db, out):
    views = os.path.join(ROOT, "analysis", "experiment_views.sql")
    env = dict(os.environ, PGOPTIONS="-c search_path=experiments")
    r = subprocess.run(["psql", "-X", "-d", db, "-v", "ON_ERROR_STOP=1", "--pset=pager=off", "-f", views],
                       capture_output=True, text=True, env=env)
    q = ("SELECT * FROM cell_summary ORDER BY experiment_id, cell;\n"
         "SELECT * FROM overhead_vs_a ORDER BY metric, config;\n"
         "SELECT * FROM erasure_by_config ORDER BY config;\n")
    r2 = subprocess.run(["psql", "-X", "-d", db, "--pset=pager=off"], input=q, capture_output=True, text=True, env=env)
    with open(out, "w") as f:
        f.write("-- generated by scripts/make_figures.py from the PostgreSQL catalogue (schema experiments)\n")
        f.write("-- $ PGOPTIONS='-c search_path=experiments' psql -d %s -f analysis/experiment_views.sql\n" % db)
        f.write(r.stdout + r.stderr)
        f.write("-- $ psql: the three views\n" + r2.stdout + r2.stderr)
    return r.returncode == 0 and r2.returncode == 0


def main(argv):
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--out", default=os.path.join(ROOT, "docs", "report"))
    ap.add_argument("--db", default="forgetlsm")
    ap.add_argument("--no-sql", action="store_true")
    a = ap.parse_args(argv)
    fig, tab = os.path.join(a.out, "figures"), os.path.join(a.out, "tables")
    os.makedirs(fig, exist_ok=True)
    os.makedirs(tab, exist_ok=True)
    for name, fn in (("F1", f1), ("F2", f2), ("F3", f3), ("F4", f4), ("F5", f5), ("F6", f6), ("F7", f7), ("F8", f8)):
        fn(os.path.join(fig, name + ".svg"))
        print("wrote %s" % os.path.relpath(os.path.join(fig, name + ".svg"), ROOT))
    open(os.path.join(tab, "overhead.md"), "w").write(overhead_table())
    open(os.path.join(tab, "erasure.md"), "w").write(erasure_table())
    print("wrote docs/report/tables/overhead.md, erasure.md")
    if not a.no_sql:
        ok = sql_tables(a.db, os.path.join(tab, "sql_tables.txt"))
        print("wrote docs/report/tables/sql_tables.txt%s" % ("" if ok else " (psql reported an error; see the file)"))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
