"""Bridge endpoints added in Prompt 18 (ADR-27): records, corrections, retention, holds,
erasure resume, token status, audit events and the tamper demo on a copy of the log.

Run: bridge/.venv/bin/python -m pytest bridge/tests -q   (needs build/src/cli/forgetlsm)
"""
from __future__ import annotations

import hashlib
import os

import pytest
from fastapi.testclient import TestClient

from forgetlsm_bridge.app import create_app
from forgetlsm_bridge.engine import EngineConfig

from test_api import BIN

CGPA = '{"field":"cgpa","value":9.2}'


@pytest.fixture()
def client(tmp_path):
    if not os.access(BIN, os.X_OK):
        pytest.skip("engine binary not built")
    app = create_app(EngineConfig(BIN, str(tmp_path / "work")), results_dir=str(tmp_path), poll_s=0.2)
    with TestClient(app) as c:
        yield c


def new_record(c, ext="S1", until="2027-06-30", payload=CGPA):
    r = c.post("/api/records", json={"ext": ext, "valid_from": "2027-01-01", "retention_until": until,
                                     "payload": payload})
    assert r.status_code == 200, r.text
    return r.json()


# -- insert ---------------------------------------------------------------------------
def test_insert_runs_the_cli_command_and_returns_its_reply(client):
    r = new_record(client)
    assert r["ok"] and r["status"] == "OK"
    assert r["command"] == ("forgetlsm insert --ext S1 --valid-from 2027-01-01 --retention-until 2027-06-30 "
                            "--policy-class 0 --payload " + CGPA)
    assert r["text"] == "OK record_id " + r["result"]["record_id"]
    q = client.get("/api/query", params={"ext": "S1"}).json()
    assert [x["record"]["record_id"] for x in q["records"]] == [r["result"]["record_id"]]


@pytest.mark.parametrize("body,field,needle", [
    ({"valid_from": "2027-01-01", "retention_until": "2027-06-30", "payload": CGPA}, "ext", "subject ID"),
    ({"ext": "S1", "valid_from": "2027-02-30", "retention_until": "2027-06-30", "payload": CGPA}, "valid_from",
     "not a date"),
    ({"ext": "S1", "valid_from": "2027-01-01", "payload": CGPA}, "retention_until", "YYYY-MM-DD"),
    ({"ext": "S1", "valid_from": "2027-01-01", "retention_until": "2027-06-30", "payload": ""}, "payload",
     "Enter the payload"),
    ({"ext": "S1", "valid_from": "2027-01-01", "retention_until": "2027-06-30", "payload": "9.2"}, "payload",
     "JSON object"),
    ({"ext": "S1", "valid_from": "2027-01-01", "retention_until": "2027-06-30", "payload": CGPA,
      "policy_class": 7}, "policy_class", "0 or 1"),
])
def test_insert_rejects_bad_input_naming_the_field(client, body, field, needle):
    r = client.post("/api/records", json=body)
    assert r.status_code == 400
    e = r.json()["error"]
    assert e["code"] == "INVALID_INPUT" and e["field"] == field and needle in e["message"], e


# -- correct --------------------------------------------------------------------------
def test_correct_splits_the_interval_like_the_cli(client):
    rid = new_record(client)["result"]["record_id"]
    r = client.post("/api/records/%s/correct" % rid,
                    json={"ext": "S1", "valid_from": "2027-03-01", "payload": '{"field":"cgpa","value":9.5}'})
    assert r.status_code == 200, r.text
    body = r.json()
    assert body["ok"] and body["command"] == ("forgetlsm correct --ext S1 --record %s --valid-from 2027-03-01 "
                                              "--payload {\"field\":\"cgpa\",\"value\":9.5}" % rid)
    assert len(body["result"]["version_ids"]) == 2   # [01-01, 03-01) re-stated and [03-01, open)


def test_correct_with_an_end_and_the_half_open_rule(client):
    rid = new_record(client)["result"]["record_id"]
    ok = client.post("/api/records/%s/correct" % rid, json={"ext": "S1", "valid_from": "2027-03-01",
                                                            "valid_to": "2027-04-01", "payload": CGPA}).json()
    assert ok["ok"] and ok["command"].endswith("--valid-from 2027-03-01 --valid-to 2027-04-01 --payload " + CGPA)
    for to in ("2027-03-01", "2027-02-01"):   # [from, to) must not be empty
        r = client.post("/api/records/%s/correct" % rid, json={"ext": "S1", "valid_from": "2027-03-01",
                                                               "valid_to": to, "payload": CGPA})
        assert r.status_code == 400 and r.json()["error"]["field"] == "valid_to", r.text
        assert "after valid_from" in r.json()["error"]["message"]
    r = client.post("/api/records/abc/correct", json={"ext": "S1", "valid_from": "2027-03-01", "payload": CGPA})
    assert r.status_code == 400 and r.json()["error"]["field"] == "record_id"


def test_correct_of_an_unknown_record_is_an_engine_status(client):
    new_record(client)
    r = client.post("/api/records/123/correct", json={"ext": "S1", "valid_from": "2027-03-01", "payload": CGPA})
    assert r.status_code == 200 and r.json()["status"] == "NOT_FOUND"


# -- retention ------------------------------------------------------------------------
def test_retention_set_changes_the_record_and_is_audited(client):
    rid = new_record(client)["result"]["record_id"]
    r = client.put("/api/records/%s/retention" % rid, json={"ext": "S1", "retention_until": "2027-09-30"})
    assert r.status_code == 200 and r.json()["ok"], r.text
    assert r.json()["command"] == "forgetlsm retention set --ext S1 --record %s --retention-until 2027-09-30" % rid
    q = client.get("/api/query", params={"ext": "S1"}).json()
    assert q["records"][0]["record"]["retention_until"] == "2027-09-30"
    ev = client.get("/api/audit").json()
    assert [e["event_type"] for e in ev["events"]] == ["RETENTION_CHANGED"]
    r = client.put("/api/records/%s/retention" % rid, json={"ext": "S1", "retention_until": "soon"})
    assert r.status_code == 400 and r.json()["error"]["field"] == "retention_until"


# -- holds ----------------------------------------------------------------------------
def test_hold_place_and_release(client):
    rid = new_record(client)["result"]["record_id"]
    s = client.post("/api/holds", json={"ext": "S1", "scope": "SUBJECT"}).json()
    assert s["ok"] and s["command"] == "forgetlsm hold place --ext S1 --scope SUBJECT"
    r = client.post("/api/holds", json={"ext": "S1", "scope": "RECORD", "record_id": rid}).json()
    assert r["ok"] and r["command"] == "forgetlsm hold place --ext S1 --scope RECORD --record " + rid
    rel = client.delete("/api/holds/" + s["result"]["hold_id"]).json()
    assert rel["ok"] and rel["command"] == "forgetlsm hold release " + s["result"]["hold_id"]
    again = client.delete("/api/holds/" + s["result"]["hold_id"]).json()
    assert again["status"] == "NOT_FOUND" and "already released" in again["message"]
    holds = client.get("/api/query", params={"ext": "S1"}).json()["subject"]["result"]["holds"]
    assert [h["active"] for h in holds] == [False, True]


@pytest.mark.parametrize("body,field", [
    ({"ext": "S1", "scope": "BOTH"}, "scope"),
    ({"ext": "S1", "scope": "RECORD"}, "record_id"),
    ({"ext": "S1", "scope": "SUBJECT", "record_id": "5"}, "record_id"),
    ({"scope": "SUBJECT"}, "ext"),
])
def test_hold_place_rejects_bad_scope_combinations(client, body, field):
    r = client.post("/api/holds", json=body)
    assert r.status_code == 400 and r.json()["error"]["field"] == field, r.text


def test_hold_release_needs_a_numeric_id(client):
    r = client.delete("/api/holds/x1")
    assert r.status_code == 400 and r.json()["error"]["field"] == "hold_id"


# -- erasure resume and token status --------------------------------------------------
def test_resume_after_stop_after_block_then_token_status_has_the_marker(client):
    new_record(client, until="2027-01-01")   # retention already over: eligible at once
    req = client.post("/api/erasure", json={"ext": "S1", "stop_after_block": True}).json()
    rid = req["request"]["result"]["request_id"]
    token = req["status"]["result"]["token"]
    st = client.get("/api/erasure/" + rid).json()
    assert st["result"]["state"] == "ACCESS_BLOCKED" and st["result"]["paused"]
    r = client.post("/api/erasure/%s/resume" % rid).json()
    assert r["ok"] and r["command"] == "forgetlsm erase resume " + rid
    assert client.get("/api/erasure/" + rid).json()["result"]["state"] == "COMPLETED"
    t = client.get("/api/token/" + token).json()
    assert t["command"] == "forgetlsm token-status " + token
    assert t["result"]["status"] == "ERASED" and t["result"]["state"] == "COMPLETED"
    assert t["result"]["request_id"] == rid and t["result"]["versions_erased"] == 1
    assert isinstance(t["result"]["erased_at"], int)
    assert client.get("/api/token/zz").status_code == 400
    assert client.post("/api/erasure/abc/resume").status_code == 400


# -- audit events ---------------------------------------------------------------------
def test_audit_lists_events_and_pages_after_a_seq(client):
    new_record(client)
    client.post("/api/erasure", json={"ext": "S1"})
    ev = client.get("/api/audit").json()["events"]
    assert [e["event_type"] for e in ev] == ["ERASURE_REQUESTED", "ERASURE_POSTPONED"]
    assert ev[0]["prev_hash"] == "0" * 64 and ev[1]["prev_hash"] == ev[0]["hash"]
    later = client.get("/api/audit", params={"after_seq": 1}).json()["events"]
    assert [e["seq"] for e in later] == [2]
    assert client.get("/api/audit", params={"after_seq": "x"}).status_code == 400


# -- tamper demo on a copy ------------------------------------------------------------
def test_tamper_flips_a_byte_in_a_copy_and_never_touches_the_real_log(client):
    new_record(client)
    client.post("/api/erasure", json={"ext": "S1"})
    client.post("/api/holds", json={"ext": "S1", "scope": "SUBJECT"})
    real = client.app.state.bridge.engine.audit_log_path()
    before = hashlib.sha256(open(real, "rb").read()).hexdigest()
    r = client.post("/api/verify/tamper", json={"seq": 2})
    assert r.status_code == 200, r.text
    t = r.json()
    assert t["seq"] == 2
    assert t["before"]["status"] == "OK" and t["before"]["text"].startswith("OK (3 events")
    assert t["after"]["result"]["outcome"] == "HASH_MISMATCH" and t["after"]["result"]["seq"] == 2
    assert t["after"]["text"] == "HASH_MISMATCH at seq 2 (event edited)"
    assert "verify-log" in t["after"]["command"] and t["copy"] in t["after"]["command"]
    assert not os.path.exists(t["copy"])                  # the temporary copy is removed
    after = hashlib.sha256(open(real, "rb").read()).hexdigest()
    assert before == after and t["real_log_sha256"] == {"before": before, "after": after}
    assert client.post("/api/verify").json()["verify"]["status"] == "OK"


def test_tamper_defaults_to_the_middle_event_and_checks_the_seq(client):
    new_record(client)
    client.post("/api/erasure", json={"ext": "S1"})
    client.post("/api/holds", json={"ext": "S1", "scope": "SUBJECT"})
    assert client.post("/api/verify/tamper", json={}).json()["seq"] == 2
    r = client.post("/api/verify/tamper", json={"seq": 9})
    assert r.status_code == 400 and r.json()["error"]["field"] == "seq"


def test_tamper_with_no_events_says_so(client):
    r = client.post("/api/verify/tamper", json={})
    assert r.status_code == 409 and r.json()["error"]["code"] == "NO_EVENTS"
