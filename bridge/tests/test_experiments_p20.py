"""GET /api/results/{experiment}/cells (Prompt 20, ADR-31): per-cell medians with min-max over
the runs of a cell, the censoring rule ("> T_max" when fewer than half the requests completed,
never a number), windows and the per-second series.

The run directories are small hand-built files in fl_bench's format (written into a temporary
directory by the test), so the aggregation can be checked exactly and the test does not compete
for CPU with experiment runs.

Run: bridge/.venv/bin/python -m pytest bridge/tests/test_experiments_p20.py -q
"""
from __future__ import annotations

import json
import os

import pytest
from fastapi.testclient import TestClient

from forgetlsm_bridge import experiments as EX
from forgetlsm_bridge.app import create_app
from forgetlsm_bridge.engine import EngineConfig

from test_api import BIN

S = 1_000_000


def write_run(d, config="D", requests=4, completed=4, managed_s=(1, 2, 3, 4), read_lat=(10, 20, 30, 40), wa=(1, 2, 3)):
    """A run whose measured phase starts at 1 s; the erasure burst starts at 10 s."""
    os.makedirs(d)
    enc = config in "BD"
    json.dump({"config": config, "encrypt": enc, "cleanup": "prioritized" if config in "CD" else "background",
               "seed": 42, "git_commit": "a" * 40, "git_dirty": False, "trace_file": "/nonexistent.jsonl"},
              open(os.path.join(d, "manifest.json"), "w"))
    json.dump({"requests": requests, "completed": completed, "censored": requests - completed, "valid": True,
               "tmax_s": 600.0, "replay_s": 5.0, "operations": 100, "phase_start_us": {"measure": 1 * S}},
              open(os.path.join(d, "summary.json"), "w"))
    json.dump({"rocksdb_tickers": {"rocksdb.flush.write.bytes": wa[0], "rocksdb.compact.write.bytes": wa[1],
                                   "rocksdb.wal.bytes": wa[2]}, "logical_bytes_written": 1,
               "cleanup": {"deadline_missed": 1}, "deepest_level_with_files": 2},
              open(os.path.join(d, "statistics.json"), "w"))
    with open(os.path.join(d, "erasure_timeline.csv"), "w") as f:
        f.write("seq,request_id,state,t_request,t_authorized,t_blocked,t_key_removed,t_tombstoned,t_clean,censored\n")
        for i in range(requests):
            t0 = 10 * S + i
            done = i < completed
            clean = t0 + int(managed_s[i] * S) if done else ""
            key = t0 + 200 if enc else ""
            f.write("%d,%d,%s,%d,%d,%d,%s,%d,%s,%d\n" % (i, 100 + i, "COMPLETED" if done else "CLEANUP_PENDING",
                                                       t0, t0, t0 + 100, key, t0 + 300, clean, 0 if done else 1))
    with open(os.path.join(d, "latency.csv"), "w") as f:
        f.write("seq,thread,op,start_us,latency_us,status\n")
        f.write("0,0,read_current,%d,99999,OK\n" % (S // 2))           # load phase: excluded
        for i, lat in enumerate(read_lat):                              # baseline (before 10 s)
            f.write("%d,0,read_current,%d,%d,OK\n" % (i + 1, 2 * S + i, lat))
        f.write("9,0,read_current,%d,500,OK\n" % (10 * S + 5))          # burst, second 0
        f.write("10,0,correct,%d,700,OK\n" % (11 * S))                   # burst, second 1


def cell_dir(tmp, exp, cell, n):
    return os.path.join(tmp, exp, "%s_%s_r%d" % (exp, cell, n))


CELL_D = "D_s10000_v4_f5_dl5_b1_c0"
CELL_A = "A_s10000_v4_f5_dl5_b1_c0"


@pytest.fixture()
def results(tmp_path):
    t = str(tmp_path)
    write_run(cell_dir(t, "E2", CELL_D, 1), managed_s=(1, 2, 3, 4), read_lat=(10, 20, 30, 40), wa=(1, 1, 1))
    write_run(cell_dir(t, "E2", CELL_D, 2), managed_s=(2, 3, 4, 5), read_lat=(20, 30, 40, 50), wa=(2, 2, 2))
    write_run(cell_dir(t, "E2", CELL_D, 3), managed_s=(3, 4, 5, 6), read_lat=(30, 40, 50, 60), wa=(3, 3, 3))
    # A: two runs where 1 of 4 completed (censored) and one where 3 of 4 completed
    write_run(cell_dir(t, "E2", CELL_A, 1), config="A", completed=1)
    write_run(cell_dir(t, "E2", CELL_A, 2), config="A", completed=1)
    write_run(cell_dir(t, "E2", CELL_A, 3), config="A", completed=3)
    os.makedirs(os.path.join(t, "E2", "not_a_cell_name"))
    return t


def test_parse_cell_names():
    p = EX.parse("E3_C_s10000_v4_f0p1_dl30_b2_c1_r3")
    assert p == {"experiment": "E3", "cell": "C_s10000_v4_f0p1_dl30_b2_c1", "run": 3, "config": "C",
                 "subjects": 10000, "versions": 4, "erasure_pct": 0.1, "deadline_s": 30, "budget": 2,
                 "coalesce": True}
    assert EX.parse("D_10000") is None


def test_medians_and_ranges_over_the_runs_of_a_cell(results):
    out = EX.cells(os.path.join(results, "E2"), "E2")
    assert out["skipped"] == ["not_a_cell_name"]
    d = next(c for c in out["cells"] if c["cell"] == CELL_D)
    assert d["valid_runs"] == 3 and d["commits"] == ["a" * 40]
    assert d["label"]["config"] == "D" and d["label"]["seed"] == 42
    m = d["agg"]["managed_median_us"]
    # per-run medians of managed-file latency: 2.5 s, 3.5 s, 4.5 s -> median 3.5 s, range 2.5-4.5 s
    assert (m["median"], m["min"], m["max"], m["over_tmax"]) == (3.5 * S, 2.5 * S, 4.5 * S, False)
    wa = d["agg"]["write_amplification"]
    assert (wa["median"], wa["min"], wa["max"]) == (6, 3, 9)
    # baseline read_current p95 (nearest rank of 4 values = the 4th): 40, 50, 60 -> 50
    assert d["agg"]["baseline.read_current.p95"]["median"] == 50
    # the load-phase 99999 us row is outside the measured phase
    assert d["agg"]["all.read_current.p99"]["max"] == 500
    assert d["agg"]["burst.correct.p95"]["median"] == 700
    assert d["agg"]["access_median_us"]["median"] == 200          # t_key_removed - t_authorized (encryption on)


def test_censored_cell_is_over_tmax_never_a_number(results):
    out = EX.cells(os.path.join(results, "E2"), "E2")
    a = next(c for c in out["cells"] if c["cell"] == CELL_A)
    m = a["agg"]["managed_median_us"]
    assert m["over_tmax"] is True and m["median"] is None and m["runs_over_tmax"] == 2
    assert [r["censored"] for r in a["runs"]] == [True, True, False]
    assert [r["managed_median_us"] for r in a["runs"]][:2] == [None, None]
    assert a["agg"]["access_median_us"]["median"] == 100           # t_blocked - t_authorized (no key in A)
    assert a["agg"]["deadline_missed"] is None                     # background cleanup has no deadline


def test_series_per_second_around_the_burst(results):
    d = next(c for c in EX.cells(os.path.join(results, "E2"), "E2")["cells"] if c["cell"] == CELL_D)
    by_t = {s["t"]: s for s in d["series"]}
    assert by_t[0]["read_current_p95"] == 500 and by_t[1]["correct_p95"] == 700
    assert by_t[-8]["read_current_p95"] == 50                      # 2 s is 8 s before the first request


def test_cells_endpoint(results, tmp_path):
    app = create_app(EngineConfig(BIN, str(tmp_path / "work")), results_dir=results, poll_s=0.2)
    with TestClient(app) as c:
        r = c.get("/api/results/E2/cells")
        assert r.status_code == 200, r.text
        assert [x["cell"] for x in r.json()["cells"]] == [CELL_A, CELL_D]
        assert c.get("/api/results/E4/cells").json()["error"]["code"] == "NO_RESULTS"
        assert c.get("/api/results/PILOT/cells").status_code == 400
        assert c.get("/api/results/e2/%s_%s_r1" % ("E2", CELL_D)).status_code == 200   # run detail via results/E2
        assert len(c.get("/api/results/E2").json()["runs"]) == 6
