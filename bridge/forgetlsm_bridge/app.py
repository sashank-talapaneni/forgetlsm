"""FastAPI bridge between the console UI and one `forgetlsm session` process (P8a, ADR-24).

The UI never reads RocksDB or key files; every answer here comes from an engine command,
and every reply carries the CLI command and the exact text the CLI prints.

  GET    /api/state                 clock, configuration, engine and demo state, requests
  GET    /api/query                 ?ext=  -> the subject (describe) and every record's history
                                    ?ext=&record=&mode=[&v=][&k=] -> one read
  POST   /api/erasure               {"ext": ID, "stop_after_block": bool}
  DELETE /api/erasure/{request_id}  cancel
  POST   /api/verify                verify-log plus the audit events (for the chain strip)
  POST   /api/demo/{n}              run demo step n (1-10) in order; n = 0 restarts the demo
  WS     /api/events                one JSON message per command and per new audit event
  GET    /api/results/{experiment}  the measured runs under results/ (summary files only)
  GET    /api/results/{experiment}/{run}  one run reduced for the Results screen (Prompt 19)

Added in Prompt 18 (ADR-27), each a thin wrapper of one session command:
  POST   /api/records                       insert
  POST   /api/records/{record_id}/correct   correct
  PUT    /api/records/{record_id}/retention retention set
  POST   /api/holds                         hold place
  DELETE /api/holds/{hold_id}               hold release
  POST   /api/erasure/{request_id}/resume   erase resume
  GET    /api/token/{token}                 token-status (the erased marker after the tombstone)
  GET    /api/audit[?after_seq=]            log events (the chain strip)
  POST   /api/verify/tamper  {"seq": n}     verify-log on a temporary copy with one byte changed;
                                            the real log is never written (tamper.py)
"""
from __future__ import annotations

import asyncio
import json
import os
import queue
import threading
from contextlib import asynccontextmanager
from typing import Optional

from fastapi import Body, FastAPI, WebSocket, WebSocketDisconnect
from fastapi.responses import JSONResponse

from . import results as RS
from . import experiments as EX
from . import tamper as T
from . import validate as V
from .demo import Demo, DemoOrderError, transcript
from .engine import Engine, EngineConfig, EngineError, Reply

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
EXPERIMENTS = ("E1", "E2", "E3", "E4", "E5", "E6", "PILOT")


def _error(status: int, code: str, message: str, field: Optional[str] = None) -> JSONResponse:
    body = {"error": {"code": code, "message": message}}
    if field:
        body["error"]["field"] = field
    return JSONResponse(body, status_code=status)


class Hub:
    """Fan-out of events to WebSocket clients; thread-safe publish."""

    def __init__(self):
        self._q: "queue.Queue[dict]" = queue.Queue()
        self.clients: set[WebSocket] = set()

    def publish(self, msg: dict) -> None:
        self._q.put(msg)

    def drain(self) -> list[dict]:
        out = []
        while True:
            try:
                out.append(self._q.get_nowait())
            except queue.Empty:
                return out


class Bridge:
    def __init__(self, config: EngineConfig, results_dir: str, poll_s: float = 1.0):
        self.engine = Engine(config)
        self.demo = Demo(self.engine)
        self.demo_steps: list = []
        self.hub = Hub()
        self.results_dir = results_dir
        self.poll_s = poll_s
        self.last_seq = 0
        self.lock = threading.Lock()   # demo steps and polling never interleave mid-step

    def run(self, *words) -> Reply:
        reply = self.engine.run(*words)
        self.hub.publish({"type": "command", **reply.to_dict()})
        return reply

    def poll_audit(self) -> None:
        """Push audit events written since the last poll (cleanup finishes in the background)."""
        if not self.engine.running:
            return
        with self.lock:
            r = self.engine.run("log", "events", "--after-seq", str(self.last_seq))
        if r.ok:
            for e in r.result["events"]:
                self.last_seq = max(self.last_seq, int(e["seq"]))
                self.hub.publish({"type": "audit", "event": e})


class _Paused:
    """Holds the demo lock and the engine's command lock: no command runs while the log is copied."""

    def __init__(self, b: "Bridge"):
        self.b = b

    def __enter__(self):
        self.b.lock.acquire()
        self.b.engine.command_lock.acquire()

    def __exit__(self, *exc):
        self.b.engine.command_lock.release()
        self.b.lock.release()


def create_app(config: EngineConfig, results_dir: Optional[str] = None, poll_s: float = 1.0,
               fresh: bool = True) -> FastAPI:
    b = Bridge(config, results_dir or os.path.join(ROOT, "results"), poll_s)

    async def pump():
        while True:
            await asyncio.sleep(b.poll_s)
            try:
                await asyncio.to_thread(b.poll_audit)
            except EngineError:
                pass
            msgs = b.hub.drain()
            for ws in list(b.hub.clients):
                try:
                    for m in msgs:
                        await ws.send_text(json.dumps(m))
                except Exception:   # a closed socket: forget it
                    b.hub.clients.discard(ws)

    @asynccontextmanager
    async def lifespan(_app):
        if fresh:
            b.engine.reset()
        else:
            b.engine.start()
        task = asyncio.create_task(pump())
        try:
            yield
        finally:
            task.cancel()
            b.engine.stop()

    app = FastAPI(title="ForgetLSM bridge", lifespan=lifespan)
    app.state.bridge = b

    @app.exception_handler(V.InvalidInput)
    async def _invalid(_req, e: V.InvalidInput):
        return _error(400, "INVALID_INPUT", e.message, e.field)

    @app.exception_handler(EngineError)
    async def _engine(_req, e: EngineError):
        return _error(503, "ENGINE_UNAVAILABLE", str(e))

    def reply_response(r: Reply) -> JSONResponse:
        if r.status == "USAGE":
            return JSONResponse({"error": {"code": "INVALID_INPUT", "message": r.message}, "reply": r.to_dict()},
                                status_code=400)
        return JSONResponse(r.to_dict())

    @app.get("/api/state")
    def state():
        clock = b.run("clock", "show")
        reqs = b.run("erase", "list")
        return {
            "engine": {"running": b.engine.running, "clock": config.clock, "encrypt": config.encrypt,
                       "cleanup": config.cleanup,
                       "config": {("off", "background"): "A", ("on", "background"): "B",
                                  ("off", "prioritized"): "C", ("on", "prioritized"): "D"}[
                           (config.encrypt, config.cleanup)]},
            "today": clock.result["today"] if clock.ok else None,
            "requests": reqs.result["requests"] if reqs.ok else [],
            "demo": {"done": b.demo.done, "next": b.demo.done + 1 if b.demo.done < 10 else None},
            "audit_last_seq": b.last_seq,
        }

    @app.get("/api/query")
    def query(ext: str, record: Optional[str] = None, mode: Optional[str] = None, v: Optional[str] = None,
              k: Optional[str] = None):
        ext = V.external_id(ext)
        if record is None and mode is None:
            d = b.run("describe", ext)
            if not d.ok:
                return reply_response(d)
            histories = []
            for rec in d.result["records"]:
                h = b.run("read", "--mode", "history", "--ext", ext, "--record", rec["record_id"])
                histories.append({"record": rec, "history": h.to_dict()})
            return {"subject": d.to_dict(), "records": histories}
        record = V.numeric_id(record, "record", "record ID")
        mode = V.mode(mode)
        words = ["read", "--mode", mode, "--ext", ext, "--record", record]
        if mode in ("valid", "bitemporal"):
            words += ["--v", V.day(v, "v")]
        if mode in ("known", "bitemporal"):
            words += ["--k", V.tx_time(k, "k")]
        return reply_response(b.run(*words))

    @app.post("/api/erasure")
    def erasure(body: dict = Body(...)):
        ext = V.external_id(body.get("ext"))
        stop = body.get("stop_after_block", False)
        if not isinstance(stop, bool):
            raise V.InvalidInput("stop_after_block", "stop_after_block must be true or false.")
        words = ["erase", "request", ext] + (["--stop-after", "block"] if stop else [])
        r = b.run(*words)
        if not r.ok:
            return reply_response(r)
        st = b.run("erase", "status", r.result["request_id"])
        return {"request": r.to_dict(), "status": st.to_dict()}

    @app.get("/api/erasure/{request_id}")
    def erasure_status(request_id: str):
        return reply_response(b.run("erase", "status", V.numeric_id(request_id, "request_id", "request ID")))

    @app.delete("/api/erasure/{request_id}")
    def erasure_cancel(request_id: str):
        return reply_response(b.run("erase", "cancel", V.numeric_id(request_id, "request_id", "request ID")))

    @app.post("/api/verify")
    def verify():
        r = b.run("verify-log")
        ev = b.run("log", "events")
        return {"verify": r.to_dict(), "events": ev.result["events"] if ev.ok else []}

    # -- Prompt 18: records, holds, resume, token status, audit, tamper (ADR-27) ---------
    def body_of(body) -> dict:
        if not isinstance(body, dict):
            raise V.InvalidInput("body", "The request body must be a JSON object.")
        return body

    @app.post("/api/records")
    def record_insert(body: dict = Body(...)):
        body = body_of(body)
        ext = V.external_id(body.get("ext"))
        start = V.day(body.get("valid_from"), "valid_from")
        until = V.day(body.get("retention_until"), "retention_until")
        pc = V.policy_class(body.get("policy_class"))
        payload = V.payload(body.get("payload"))
        return reply_response(b.run("insert", "--ext", ext, "--valid-from", start, "--retention-until", until,
                                    "--policy-class", pc, "--payload", payload))

    @app.post("/api/records/{record_id}/correct")
    def record_correct(record_id: str, body: dict = Body(...)):
        body = body_of(body)
        rid = V.numeric_id(record_id, "record_id", "record ID")
        ext = V.external_id(body.get("ext"))
        start = V.day(body.get("valid_from"), "valid_from")
        end = V.interval_end(start, body.get("valid_to"))
        payload = V.payload(body.get("payload"))
        words = ["correct", "--ext", ext, "--record", rid, "--valid-from", start]
        if end:
            words += ["--valid-to", end]
        return reply_response(b.run(*words, "--payload", payload))

    @app.put("/api/records/{record_id}/retention")
    def record_retention(record_id: str, body: dict = Body(...)):
        body = body_of(body)
        rid = V.numeric_id(record_id, "record_id", "record ID")
        ext = V.external_id(body.get("ext"))
        until = V.day(body.get("retention_until"), "retention_until")
        return reply_response(b.run("retention", "set", "--ext", ext, "--record", rid, "--retention-until", until))

    @app.post("/api/holds")
    def hold_place(body: dict = Body(...)):
        body = body_of(body)
        ext = V.external_id(body.get("ext"))
        sc = V.scope(body.get("scope"))
        rec = body.get("record_id")
        words = ["hold", "place", "--ext", ext, "--scope", sc]
        if sc == "RECORD":
            words += ["--record", V.numeric_id(rec, "record_id", "record ID for a RECORD hold")]
        elif rec not in (None, ""):
            raise V.InvalidInput("record_id", "A SUBJECT hold covers every record: leave the record empty.")
        return reply_response(b.run(*words))

    @app.delete("/api/holds/{hold_id}")
    def hold_release(hold_id: str):
        return reply_response(b.run("hold", "release", V.numeric_id(hold_id, "hold_id", "hold ID")))

    @app.post("/api/erasure/{request_id}/resume")
    def erasure_resume(request_id: str):
        return reply_response(b.run("erase", "resume", V.numeric_id(request_id, "request_id", "request ID")))

    @app.get("/api/token/{token}")
    def token_status(token: str):
        return reply_response(b.run("token-status", V.token(token)))

    @app.get("/api/audit")
    def audit(after_seq: Optional[str] = None):
        words = ["log", "events"]
        if after_seq is not None:
            words += ["--after-seq", str(V.seq(after_seq, "after_seq"))]
        r = b.run(*words)
        if not r.ok:
            return reply_response(r)
        return {"events": r.result["events"], "command": r.command}

    @app.post("/api/verify/tamper")
    def verify_tamper(body: dict = Body(default={})):
        body = body_of(body or {})
        seq = None if body.get("seq") in (None, "") else V.seq(body.get("seq"))
        try:
            out = T.run(config.binary, config.log, seq, prepare=lambda: _Paused(b))
        except T.TamperError as e:
            return _error(409, e.code, e.message)
        except ValueError:
            return _error(400, "INVALID_INPUT", "There is no event with that sequence number.", "seq")
        for key in ("before", "after"):
            b.hub.publish({"type": "command", "tamper": True, **out[key]})
        return out

    @app.post("/api/demo/{n}")
    def demo(n: int):
        if n == 0:
            with b.lock:
                b.engine.reset()
                b.demo.reset_state()
                b.demo_steps = []
                b.last_seq = 0
            b.hub.publish({"type": "demo", "restarted": True})
            return {"restarted": True, "lines": transcript([])[:2]}
        try:
            with b.lock:
                step = b.demo.run_step(n)
        except DemoOrderError as e:
            return _error(409, "DEMO_ORDER", str(e))
        b.demo_steps.append(step)
        for c in step.commands:
            b.hub.publish({"type": "command", "demo_step": n, **c})
        b.hub.publish({"type": "demo", "step": n})
        out = step.to_dict()
        out["next"] = n + 1 if n < 10 else None
        if n == 10:
            out["transcript"] = transcript(b.demo_steps)
        return out

    @app.websocket("/api/events")
    async def events(ws: WebSocket):
        await ws.accept()
        b.hub.clients.add(ws)
        await ws.send_text(json.dumps({"type": "hello", "audit_last_seq": b.last_seq}))
        try:
            while True:
                await ws.receive_text()   # clients send nothing useful; this detects close
        except WebSocketDisconnect:
            b.hub.clients.discard(ws)

    @app.get("/api/results/{experiment}")
    def results(experiment: str):
        exp = experiment.upper()
        if exp not in EXPERIMENTS:
            return _error(400, "INVALID_INPUT", "Experiment must be one of: %s." % ", ".join(EXPERIMENTS),
                          "experiment")
        base = _exp_dir(exp)
        runs = []
        if os.path.isdir(base):
            for name in sorted(os.listdir(base)):
                d = os.path.join(base, name)
                try:
                    with open(os.path.join(d, "summary.json")) as f:
                        summary = json.load(f)
                except (OSError, ValueError):
                    continue
                files = sorted(x for x in os.listdir(d) if x.endswith((".csv", ".json")))
                entry = {"run": name, "summary": summary, "files": files,
                         "written_at": RS.written_at(os.path.join(d, "summary.json"))}
                try:
                    entry["label"] = RS.label(d)
                except (OSError, ValueError):
                    pass
                runs.append(entry)
        if not runs:
            return _error(404, "NO_RESULTS", "No measured runs for %s yet (results/%s is empty)." % (exp, exp.lower()))
        return {"experiment": exp, "measured": True, "runs": runs}

    def _exp_dir(exp: str) -> str:
        """results/pilot (lower case, scripts/pilot.sh) or results/E1..E6 (scripts/run_all.py)."""
        low = os.path.join(b.results_dir, exp.lower())
        return low if os.path.isdir(low) else os.path.join(b.results_dir, exp)

    @app.get("/api/results/{experiment}/cells")
    def result_cells(experiment: str):
        """Experiment cells: median of the per-run statistics with min-max (ADR-31)."""
        exp = experiment.upper()
        if exp not in EXPERIMENTS or exp == "PILOT":
            return _error(400, "INVALID_INPUT", "Cells exist for E1 to E6 only.", "experiment")
        out = EX.cells(_exp_dir(exp), exp)
        if not out["cells"]:
            return _error(404, "NO_RESULTS", "No measured runs for %s yet (scripts/run_all.sh writes results/%s)."
                          % (exp, exp))
        return out

    @app.get("/api/results/{experiment}/{run}")
    def result_run(experiment: str, run: str):
        exp = experiment.upper()
        if exp not in EXPERIMENTS:
            return _error(400, "INVALID_INPUT", "Experiment must be one of: %s." % ", ".join(EXPERIMENTS),
                          "experiment")
        if not RS.RUN_NAME.match(run):
            return _error(400, "INVALID_INPUT", "Run must be a directory name of letters, digits, _ . - "
                          "(not starting with a dot).", "run")
        d = os.path.join(_exp_dir(exp), run)
        need = ("manifest.json", "summary.json", "statistics.json", "erasure_timeline.csv", "latency.csv")
        if not all(os.path.isfile(os.path.join(d, f)) for f in need):
            return _error(404, "NO_RESULTS", "No measured run %s in results/%s (fl_bench writes %s)."
                          % (run, exp.lower(), ", ".join(need)))
        return {"experiment": exp, "run": run, "measured": True, **RS.detail(d)}

    return app
