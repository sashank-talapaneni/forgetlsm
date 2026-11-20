"""GET /api/results/{experiment}/{run} (Prompt 19, ADR-28): one measured fl_bench run, reduced
to what the Results screen draws. Built from a real small fl_bench run (config D), and checked
against analysis/load_catalogue.py so the console and the PostgreSQL catalogue agree.

Run: bridge/.venv/bin/python -m pytest bridge/tests -q   (needs build/src/bench/fl_bench)
"""
from __future__ import annotations

import csv
import json
import os
import re
import shutil
import subprocess
import sys

import pytest
from fastapi.testclient import TestClient

from forgetlsm_bridge.app import ROOT, create_app
from forgetlsm_bridge.engine import EngineConfig

from test_api import BIN

BENCH = os.path.join(ROOT, "build", "src", "bench", "fl_bench")
sys.path.insert(0, os.path.join(ROOT, "analysis"))
import load_catalogue as LC  # noqa: E402


@pytest.fixture(scope="module")
def runs(tmp_path_factory):
    if not (os.access(BENCH, os.X_OK) and os.access(BIN, os.X_OK)):
        pytest.skip("fl_bench or forgetlsm not built")
    base = tmp_path_factory.mktemp("results")
    pilot = base / "pilot"
    pilot.mkdir()
    trace = pilot / "trace_small.jsonl"
    subprocess.run([sys.executable, os.path.join(ROOT, "scripts", "gen_traces.py"), "--preset", "small", "--seed", "3",
                    "--out", str(trace)], check=True, capture_output=True)
    subprocess.run([BENCH, "--trace", str(trace), "--config", "D", "--out", str(pilot / "D_small"),
                    "--threads", "3", "--tmax-s", "3"], check=True, capture_output=True)
    return base


@pytest.fixture()
def client(runs, tmp_path):
    app = create_app(EngineConfig(BIN, str(tmp_path / "work")), results_dir=str(runs), poll_s=0.2)
    with TestClient(app) as c:
        yield c


def test_run_detail_has_the_label_fields(client, runs):
    r = client.get("/api/results/PILOT/D_small")
    assert r.status_code == 200, r.text
    d = r.json()
    man = json.load(open(runs / "pilot" / "D_small" / "manifest.json"))
    header = json.loads(open(runs / "pilot" / "trace_small.jsonl").readline())["trace_header"]
    assert d["measured"] is True and d["experiment"] == "PILOT" and d["run"] == "D_small"
    assert d["label"] == {"config": "D", "seed": 3, "subjects": header["generator"]["subjects"],
                          "commit": man["git_commit"], "dirty": man["git_dirty"], "encrypt": True,
                          "cleanup": "prioritized"}


def test_timeline_rows_are_the_csv_rows(client, runs):
    d = client.get("/api/results/pilot/D_small").json()
    rows = list(csv.DictReader(open(runs / "pilot" / "D_small" / "erasure_timeline.csv")))
    assert len(d["timeline"]) == len(rows) > 0
    first = d["timeline"][0]
    assert first["request_id"] == rows[0]["request_id"] and isinstance(first["request_id"], str)
    assert first["t_clean"] == (int(rows[0]["t_clean"]) if rows[0]["t_clean"] else None)
    assert first["censored"] == (rows[0]["censored"] == "1")


def test_latency_percentiles_match_the_catalogue(client, runs):
    d = client.get("/api/results/PILOT/D_small").json()
    run = runs / "pilot" / "D_small"
    measure = json.load(open(run / "summary.json"))["phase_start_us"]["measure"]
    by = {}
    for row in csv.DictReader(open(run / "latency.csv")):
        if int(row["start_us"]) >= measure:
            by.setdefault(row["op"], []).append(int(row["latency_us"]))
    assert {x["op"] for x in d["latency"]} == set(by)
    for x in d["latency"]:
        v = sorted(by[x["op"]])
        assert (x["count"], x["p50"], x["p95"], x["p99"], x["max"]) == (
            len(v), LC.pct(v, 50), LC.pct(v, 95), LC.pct(v, 99), v[-1])


def test_write_amplification_matches_the_catalogue_formula(client, runs):
    d = client.get("/api/results/PILOT/D_small").json()["write"]
    s = json.load(open(runs / "pilot" / "D_small" / "statistics.json"))
    t = s["rocksdb_tickers"]
    assert d["logical_bytes"] == s["logical_bytes_written"]
    assert d["flush_bytes"] == t["rocksdb.flush.write.bytes"]
    assert d["compaction_write_bytes"] == t["rocksdb.compact.write.bytes"]
    assert d["wal_bytes"] == t["rocksdb.wal.bytes"]
    assert d["write_amplification"] == pytest.approx(
        (d["flush_bytes"] + d["compaction_write_bytes"] + d["wal_bytes"]) / d["logical_bytes"])


def test_lsm_shape_per_column_family(client, runs):
    d = client.get("/api/results/PILOT/D_small").json()["lsm"]
    s = json.load(open(runs / "pilot" / "D_small" / "statistics.json"))
    assert d["deepest_level"] == s["deepest_level_with_files"]
    assert set(d["column_families"]) == set(s["column_families"])
    for name, cf in d["column_families"].items():
        assert cf["files_per_level"] == s["column_families"][name]["files_per_level"]
        assert cf["live_sst_bytes"] == s["column_families"][name]["live_sst_bytes"]


def test_list_includes_the_label_for_the_runs_table(client):
    r = client.get("/api/results/PILOT").json()
    assert [x["run"] for x in r["runs"]] == ["D_small"]
    assert r["runs"][0]["label"]["config"] == "D" and r["runs"][0]["label"]["seed"] == 3
    assert re.match(r"^\d{4}-\d\d-\d\dT\d\d:\d\d:\d\dZ$", r["runs"][0]["written_at"])


def test_missing_or_unsafe_run_names(client):
    assert client.get("/api/results/PILOT/nope").status_code == 404
    assert client.get("/api/results/PILOT/..").status_code in (400, 404)
    r = client.get("/api/results/PILOT/.hidden")
    assert r.status_code == 400 and r.json()["error"]["field"] == "run"
    assert client.get("/api/results/E9/D_small").json()["error"]["field"] == "experiment"


def test_subjects_null_when_the_trace_is_gone(client, runs, tmp_path):
    dst = runs / "pilot" / "D_notrace"
    shutil.copytree(runs / "pilot" / "D_small", dst)
    man = json.load(open(dst / "manifest.json"))
    man["trace_file"] = str(tmp_path / "gone.jsonl")
    json.dump(man, open(dst / "manifest.json", "w"))
    try:
        assert client.get("/api/results/PILOT/D_notrace").json()["label"]["subjects"] is None
    finally:
        shutil.rmtree(dst)
