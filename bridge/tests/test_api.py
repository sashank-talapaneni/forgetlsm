"""Bridge API tests against the real engine binary (P8a, ADR-24).

Run: bridge/.venv/bin/python -m pytest bridge/tests -q   (needs build/src/cli/forgetlsm)
"""
from __future__ import annotations

import json
import os
import re

import pytest
from fastapi.testclient import TestClient

from forgetlsm_bridge.app import ROOT, create_app
from forgetlsm_bridge.engine import EngineConfig

BIN = os.environ.get("FL_BIN", os.path.join(ROOT, "build", "src", "cli", "forgetlsm"))
EXPECTED = os.path.join(ROOT, "tests", "e2e", "demo.expected")


def mask(lines):
    """The same masking as scripts/demo_check.sh."""
    out = []
    for l in lines:
        l = re.sub(r"\b[0-9a-f]{32}\b", "<TOKEN>", l)
        out.append("timing <masked>" if l.startswith("timing ") else l)
    return out


@pytest.fixture()
def client(tmp_path):
    if not os.access(BIN, os.X_OK):
        pytest.skip("engine binary not built")
    results = tmp_path / "results"
    results.mkdir()
    app = create_app(EngineConfig(BIN, str(tmp_path / "work")), results_dir=str(results), poll_s=0.2)
    with TestClient(app) as c:
        c.results = results
        yield c


def insert(c, ext="S1", valid="2027-01-01", until="2027-02-01", payload='{"v":1}'):
    b = c.app.state.bridge
    r = b.run("insert", "--ext", ext, "--valid-from", valid, "--retention-until", until, "--payload", payload)
    assert r.ok, r.text
    return r.result["record_id"]


def test_state_reports_clock_config_and_demo(client):
    s = client.get("/api/state").json()
    assert s["engine"] == {"running": True, "clock": "sim", "encrypt": "on", "cleanup": "prioritized", "config": "D"}
    assert s["today"] == "2027-01-01"
    assert s["requests"] == []
    assert s["demo"] == {"done": 0, "next": 1}


def test_query_subject_returns_every_record_history(client):
    rid = insert(client)
    q = client.get("/api/query", params={"ext": "S1"}).json()
    assert q["subject"]["status"] == "OK"
    assert [r["record"]["record_id"] for r in q["records"]] == [rid]
    h = q["records"][0]["history"]
    assert h["command"] == "forgetlsm read --mode history --ext S1 --record " + rid
    assert h["result"]["versions"][0]["valid_start"] == "2027-01-01"
    assert h["text"].startswith("1 version(s)")


def test_query_one_read_passes_only_the_needed_times(client):
    rid = insert(client)
    r = client.get("/api/query", params={"ext": "S1", "record": rid, "mode": "bitemporal", "v": "2027-01-05",
                                         "k": "2027-01-02"}).json()
    assert r["command"].endswith("--v 2027-01-05 --k 2027-01-02")
    assert r["status"] == "OK" and len(r["result"]["versions"]) == 1
    r = client.get("/api/query", params={"ext": "S1", "record": rid, "mode": "current", "v": "junk"}).json()
    assert "--v" not in r["command"] and r["status"] == "OK"


def test_query_unknown_subject_is_an_engine_status_not_an_error(client):
    r = client.get("/api/query", params={"ext": "NOPE"})
    assert r.status_code == 200
    assert r.json()["status"] == "NOT_FOUND" and r.json()["text"].startswith("NOT_FOUND")


@pytest.mark.parametrize("params,field,needle", [
    ({"ext": ""}, "ext", "Enter a subject ID"),
    ({"ext": "bad id!"}, "ext", "1 to 64"),
    ({"ext": "S1", "record": "12x", "mode": "current"}, "record", "digits only"),
    ({"ext": "S1", "record": "1", "mode": "sideways"}, "mode", "current, valid, known, bitemporal, history"),
    ({"ext": "S1", "record": "1", "mode": "valid", "v": "2027-02-30"}, "v", "is not a date"),
    ({"ext": "S1", "record": "1", "mode": "valid"}, "v", "YYYY-MM-DD"),
    ({"ext": "S1", "record": "1", "mode": "known", "k": "soon"}, "k", "not a transaction time"),
])
def test_invalid_query_inputs_name_the_field(client, params, field, needle):
    r = client.get("/api/query", params=params)
    assert r.status_code == 400
    e = r.json()["error"]
    assert e["code"] == "INVALID_INPUT" and e["field"] == field and needle in e["message"]


def test_erasure_request_then_cancel_while_postponed(client):
    insert(client, until="2027-06-30")
    r = client.post("/api/erasure", json={"ext": "S1"})
    assert r.status_code == 200
    st = r.json()["status"]["result"]
    assert st["state"] == "POSTPONED" and st["blockers"]
    rid = st["request_id"]
    assert client.get("/api/erasure/" + rid).json()["result"]["state"] == "POSTPONED"
    c = client.delete("/api/erasure/" + rid).json()
    assert c["status"] == "OK" and c["command"] == "forgetlsm erase cancel " + rid
    assert client.get("/api/erasure/" + rid).json()["result"]["state"] == "CANCELLED"


def test_erasure_stop_after_block_and_bad_body(client):
    insert(client)
    client.app.state.bridge.run("clock", "advance", "--to", "2027-03-01")
    r = client.post("/api/erasure", json={"ext": "S1", "stop_after_block": True}).json()
    assert r["request"]["command"] == "forgetlsm erase request S1 --stop-after block"
    assert r["status"]["result"]["state"] == "ACCESS_BLOCKED"
    bad = client.post("/api/erasure", json={"ext": "S1", "stop_after_block": "yes"})
    assert bad.status_code == 400 and bad.json()["error"]["field"] == "stop_after_block"
    assert client.delete("/api/erasure/abc").json()["error"]["field"] == "request_id"


def test_verify_returns_chain_and_detects_tampering(client):
    insert(client)
    client.app.state.bridge.run("clock", "advance", "--to", "2027-03-01")
    client.post("/api/erasure", json={"ext": "S1"})
    v = client.post("/api/verify").json()
    assert v["verify"]["result"]["outcome"] == "OK"
    ev = v["events"]
    assert ev[0]["prev_hash"] == "0" * 64
    assert all(ev[i]["prev_hash"] == ev[i - 1]["hash"] for i in range(1, len(ev)))
    from forgetlsm_bridge.demo import flip_one_byte
    seq = flip_one_byte(client.app.state.bridge.engine.audit_log_path())
    v = client.post("/api/verify").json()["verify"]["result"]
    assert v["outcome"] == "HASH_MISMATCH" and v["seq"] == seq


def test_websocket_pushes_commands_and_audit_events(client):
    with client.websocket_connect("/api/events") as ws:
        assert json.loads(ws.receive_text())["type"] == "hello"
        insert(client)
        client.app.state.bridge.run("clock", "advance", "--to", "2027-03-01")
        client.post("/api/erasure", json={"ext": "S1"})
        seen = {"command": 0, "audit": set()}
        for _ in range(200):
            m = json.loads(ws.receive_text())
            if m["type"] == "command":
                seen["command"] += 1
            elif m["type"] == "audit":
                seen["audit"].add(m["event"]["event_type"])
            if "ERASURE_COMPLETED" in seen["audit"] or "CLEANUP_COMPLETED" in seen["audit"]:
                break
        assert seen["command"] >= 2
        assert {"ERASURE_REQUESTED", "ACCESS_BLOCKED"} <= seen["audit"]


def test_results_lists_measured_runs_and_says_when_there_are_none(client):
    r = client.get("/api/results/E1")
    assert r.status_code == 404 and "No measured runs" in r.json()["error"]["message"]
    assert client.get("/api/results/E9").json()["error"]["field"] == "experiment"
    run = client.results / "e1" / "D_small"
    run.mkdir(parents=True)
    (run / "summary.json").write_text(json.dumps({"requests": 3, "completed": 3}))
    (run / "latency.csv").write_text("op,latency_us\n")
    r = client.get("/api/results/e1").json()
    # Prompt 19 (ADR-28) added written_at to each run (and label when a manifest exists)
    assert r["runs"][0].pop("written_at").endswith("Z")
    assert r["runs"] == [{"run": "D_small", "summary": {"requests": 3, "completed": 3},
                          "files": ["latency.csv", "summary.json"]}]


def test_demo_runs_in_order_and_matches_demo_expected(client):
    assert client.post("/api/demo/2").status_code == 409
    steps = []
    for n in range(1, 11):
        r = client.post("/api/demo/%d" % n)
        assert r.status_code == 200, r.text
        steps.append(r.json())
        assert client.get("/api/state").json()["demo"]["done"] == n
    assert steps[0]["commands"][0]["command"] == "forgetlsm clock show"
    assert steps[3]["commands"][1]["text"].startswith("OK request_id")
    with open(EXPECTED) as f:
        expected = f.read().rstrip("\n").split("\n")
    assert mask(steps[9]["transcript"]) == expected
    assert client.post("/api/demo/11").status_code == 409
    assert client.post("/api/demo/0").json()["restarted"] is True
    assert client.get("/api/state").json()["demo"] == {"done": 0, "next": 1}
    assert client.post("/api/demo/1").status_code == 200
