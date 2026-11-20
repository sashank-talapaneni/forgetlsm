"""Live-demo cleanup deadline (ADR-30): the bridge starts its engine with
--cleanup-deadline-s 120, so a presenter pausing between steps 8 and 9 (cleanup paused at 8,
run at 9) does not get a DEADLINE_MISSED event, and step 10 still matches demo.expected
(12 events). The control case with the engine default (5 s) shows the pause is long enough
to miss a 5 s deadline.

Run: bridge/.venv/bin/python -m pytest bridge/tests/test_demo_deadline.py -q
"""
from __future__ import annotations

import os
import time

import pytest
from fastapi.testclient import TestClient

from forgetlsm_bridge.app import create_app
from forgetlsm_bridge.engine import EngineConfig
from test_api import BIN, EXPECTED, mask

PAUSE_S = 6.0  # longer than the engine default deadline of 5 s


def run_demo_with_pause(tmp_path, cfg):
    app = create_app(cfg, results_dir=str(tmp_path), poll_s=0.2)
    with TestClient(app) as c:
        steps = []
        for n in range(1, 11):
            if n == 9:
                time.sleep(PAUSE_S)
            r = c.post("/api/demo/%d" % n)
            assert r.status_code == 200, r.text
            steps.append(r.json())
        events = c.app.state.bridge.run("log", "events").result["events"]
    return steps, [e["event_type"] for e in events]


@pytest.fixture()
def need_bin():
    if not os.access(BIN, os.X_OK):
        pytest.skip("engine binary not built")


def test_bridge_engine_uses_a_120_s_cleanup_deadline(tmp_path):
    cfg = EngineConfig(BIN, str(tmp_path / "w"))
    assert cfg.cleanup_deadline_s == 120
    argv = cfg.argv()
    assert argv[argv.index("--cleanup-deadline-s") + 1] == "120"
    assert argv[-1] == "session"


def test_pause_before_step_9_logs_no_deadline_missed(tmp_path, need_bin):
    steps, types = run_demo_with_pause(tmp_path, EngineConfig(BIN, str(tmp_path / "w")))
    assert "DEADLINE_MISSED" not in types
    assert len(types) == 12
    with open(EXPECTED) as f:
        expected = f.read().rstrip("\n").split("\n")
    assert mask(steps[9]["transcript"]) == expected


def test_control_engine_default_deadline_is_missed_by_the_same_pause(tmp_path, need_bin):
    steps, types = run_demo_with_pause(tmp_path, EngineConfig(BIN, str(tmp_path / "w"), cleanup_deadline_s=5))
    assert "DEADLINE_MISSED" in types
    assert any("OK (13 events" in line for line in steps[9]["transcript"])
