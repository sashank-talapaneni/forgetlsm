"""The bridge served by a real uvicorn server: HTTP and the WebSocket (ADR-24 item 8).

FastAPI's TestClient runs the app in process and does not need a WebSocket library;
uvicorn does. This test starts uvicorn on a free port and connects with a real client.
"""
from __future__ import annotations

import asyncio
import json
import os
import socket
import threading
import time
import urllib.request

import pytest
import uvicorn
import websockets

from forgetlsm_bridge.app import create_app
from forgetlsm_bridge.engine import EngineConfig
from test_api import BIN


def free_port() -> int:
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def test_uvicorn_serves_http_and_the_websocket(tmp_path):
    if not os.access(BIN, os.X_OK):
        pytest.skip("engine binary not built")
    port = free_port()
    app = create_app(EngineConfig(BIN, str(tmp_path / "work")), results_dir=str(tmp_path), poll_s=0.2)
    server = uvicorn.Server(uvicorn.Config(app, host="127.0.0.1", port=port, log_level="warning"))
    t = threading.Thread(target=server.run, daemon=True)
    t.start()
    try:
        for _ in range(100):
            if server.started:
                break
            time.sleep(0.05)
        assert server.started
        state = json.load(urllib.request.urlopen(f"http://127.0.0.1:{port}/api/state"))
        assert state["today"] == "2027-01-01"

        async def talk():
            async with websockets.connect(f"ws://127.0.0.1:{port}/api/events") as ws:
                assert json.loads(await ws.recv())["type"] == "hello"
                req = urllib.request.Request(f"http://127.0.0.1:{port}/api/demo/1", method="POST")
                await asyncio.to_thread(urllib.request.urlopen, req)
                for _ in range(50):
                    m = json.loads(await asyncio.wait_for(ws.recv(), 5))
                    if m["type"] == "command":
                        return m
            return None

        m = asyncio.run(talk())
        assert m is not None and m["command"].startswith("forgetlsm ")
    finally:
        server.should_exit = True
        t.join(timeout=30)
