"""The ten demo steps of docs/evaluation.md section 2, run through the live engine (ADR-24).

Each step produces the same lines scripts/demo.sh prints for that step, so the bridge's
transcript can be checked against the locked tests/e2e/demo.expected. Steps run in order;
state found by earlier steps (record ids, request id, hold id, token, the key listing of
step 4) is read back from the engine, never assumed.
"""
from __future__ import annotations

import json
from dataclasses import dataclass, field

from .engine import Engine, Reply

TITLES = {
    1: "Clock 2027-01-01. Insert the CGPA record (9.2) and the advisory-note record",
    2: "Advance to 2027-03-10. Correct CGPA to 9.5 effective 2027-03-01",
    3: "Query (v 2027-03-05, k 2027-03-06), then (v 2027-03-05, k 2027-03-11)",
    4: "Advance to 2027-03-15. Request erasure (stop after the block, ADR-1)",
    5: "Advance to 2027-06-01. Place a SUBJECT hold. Advance to 2027-07-01",
    6: "Release the hold",
    7: "Repeat the step 3 queries, try a correction, restart, repeat the queries",
    8: "Resume the erasure; compare the key directory with step 4",
    9: "inspect-files, let the scheduler run the cleanup job, inspect-files again",
    10: "verify-log; flip one byte in the log; verify-log again",
}
HEADER = ["ForgetLSM demo: configuration D (encryption on, prioritized cleanup), simulated clock, subject S000001",
          "-- engine started (forgetlsm session) --"]
FOOTER = ["", "Demo finished."]
CGPA_92 = '{"field":"cgpa","value":9.2}'
CGPA_95 = '{"field":"cgpa","value":9.5}'
CGPA_99 = '{"field":"cgpa","value":9.9}'
NOTE = '{"field":"advisory_note","text":"meet the programme advisor"}'


class DemoOrderError(Exception):
    pass


@dataclass
class StepResult:
    step: int
    title: str
    lines: list[str] = field(default_factory=list)          # the demo.sh transcript of this step
    commands: list[dict] = field(default_factory=list)      # each CLI command with its reply

    def to_dict(self) -> dict:
        return {"step": self.step, "title": self.title, "lines": self.lines, "commands": self.commands}


class Demo:
    def __init__(self, engine: Engine):
        self.engine = engine
        self.reset_state()

    def reset_state(self) -> None:
        self.done = 0
        self.cgpa = self.note = self.req = self.hold = self.token = None
        self.keys_at_step4: list[str] = []

    # -- helpers ----------------------------------------------------------------------
    def _fl(self, r: StepResult, *words) -> Reply:
        reply = self.engine.run(*words)
        r.lines.append("$ " + reply.command)
        if reply.text:
            r.lines.extend(reply.text.split("\n"))
        if reply.rc != 0:
            r.lines.append("(exit %d)" % reply.rc)
        r.commands.append(reply.to_dict())
        return reply

    def _quiet(self, *words) -> Reply:
        reply = self.engine.run(*words)
        if not reply.ok:
            raise RuntimeError("%s failed: %s" % (reply.command, reply.text))
        return reply

    def _keys(self) -> list[str]:
        names = self.engine.key_files()
        return ["  key file " + n for n in names] or ["  (no key files)"]

    # -- steps ------------------------------------------------------------------------
    def run_step(self, n: int) -> StepResult:
        if n < 1 or n > 10:
            raise DemoOrderError("step must be 1 to 10")
        if n != self.done + 1:
            raise DemoOrderError("step %d cannot run now: the next step is %d (use Restart to begin again)"
                                 % (n, self.done + 1) if self.done < 10 else
                                 "the demo is finished: use Restart to begin again")
        r = StepResult(n, TITLES[n])
        getattr(self, "_step%d" % n)(r)
        self.done = n
        return r

    def _step1(self, r):
        self._fl(r, "clock", "show")
        self._fl(r, "insert", "--ext", "S000001", "--valid-from", "2027-01-01", "--retention-until", "2027-06-30",
                 "--policy-class", "0", "--payload", CGPA_92)
        self._fl(r, "insert", "--ext", "S000001", "--valid-from", "2027-01-01", "--retention-until", "2027-03-31",
                 "--policy-class", "0", "--payload", NOTE)
        recs = self._quiet("describe", "S000001").result["records"]
        self.cgpa, self.note = recs[0]["record_id"], recs[1]["record_id"]
        r.lines.append("CGPA record %s, advisory-note record %s" % (self.cgpa, self.note))
        self._fl(r, "read", "--mode", "history", "--ext", "S000001", "--record", self.cgpa)

    def _step2(self, r):
        self._fl(r, "clock", "advance", "--to", "2027-03-10")
        self._fl(r, "correct", "--ext", "S000001", "--record", self.cgpa, "--valid-from", "2027-03-01",
                 "--payload", CGPA_95)
        self._fl(r, "read", "--mode", "history", "--ext", "S000001", "--record", self.cgpa)

    def _queries(self, r):
        for k in ("2027-03-06", "2027-03-11"):
            self._fl(r, "read", "--mode", "bitemporal", "--ext", "S000001", "--record", self.cgpa,
                     "--v", "2027-03-05", "--k", k)

    def _step3(self, r):
        self._queries(r)

    def _step4(self, r):
        self._fl(r, "clock", "advance", "--to", "2027-03-15")
        self._fl(r, "erase", "request", "S000001", "--stop-after", "block")
        self.req = self._quiet("erase", "list").result["requests"][0]["request_id"]
        self.token = self._quiet("erase", "status", self.req).result["token"]
        self._fl(r, "erase", "status", self.req)
        r.lines.append("Every blocker on 2027-03-15: the CGPA record (retention_until 2027-06-30) and the advisory "
                       "note (retention_until 2027-03-31); recheck_day is the later date.")
        r.lines.append("Key directory now:")
        self.keys_at_step4 = self._keys()
        r.lines.extend(self.keys_at_step4)
        self._fl(r, "read", "--mode", "current", "--ext", "S000001", "--record", self.cgpa)

    def _step5(self, r):
        self._fl(r, "clock", "advance", "--to", "2027-06-01")
        self._fl(r, "hold", "place", "--ext", "S000001", "--scope", "SUBJECT")
        self.hold = self._quiet("describe", "S000001").result["holds"][0]["hold_id"]
        self._fl(r, "clock", "advance", "--to", "2027-07-01")
        self._fl(r, "erase", "status", self.req)

    def _step6(self, r):
        self._fl(r, "hold", "release", self.hold)
        self._fl(r, "erase", "status", self.req)

    def _step7(self, r):
        self._queries(r)
        self._fl(r, "correct", "--ext", "S000001", "--record", self.cgpa, "--valid-from", "2027-07-01",
                 "--payload", CGPA_99)
        r.lines.append("-- engine stopped; engine restarted (recovery from disk) --")
        self.engine.restart()
        self._queries(r)
        self._fl(r, "erase", "status", self.req)

    def _step8(self, r):
        self._fl(r, "cleanup", "pause")
        self._fl(r, "erase", "resume", self.req)
        self._fl(r, "erase", "status", self.req)
        r.lines.append("Key directory at step 4:")
        r.lines.extend(self.keys_at_step4)
        r.lines.append("Key directory now:")
        r.lines.extend(self._keys())
        self._fl(r, "read", "--mode", "current", "--ext", "S000001", "--record", self.cgpa)
        self._fl(r, "token-status", self.token)

    def _step9(self, r):
        self._fl(r, "inspect-files", self.token)
        self._fl(r, "cleanup", "run")
        self._fl(r, "erase", "status", self.req)
        r.lines.append("The cleanup job's own file check, from its CLEANUP_COMPLETED event in the audit log (ADR-21):")
        for e in self._quiet("log", "events").result["events"]:
            if e.get("event_type") == "CLEANUP_COMPLETED":
                d = e["details"]
                r.lines.append("  CLEANUP_COMPLETED seq %d: hits %s  files_scanned %s  entries_scanned %s  "
                               "external_id_checked %s" % (e["seq"], d["hits"], d["files_scanned"],
                                                           d["entries_scanned"], str(d["external_id_checked"]).lower()))
        self._fl(r, "inspect-files", self.token)
        r.lines.append("Note: after COMPLETED the 1 write-ahead-log hit is the COMPLETED state record itself (its Q "
                       "entry holds the token), which spec section 7 allows.")
        self._fl(r, "token-status", self.token)
        r.lines.append("access-removal latency = authorized -> key removed; managed-file erasure latency = "
                       "authorized -> file check")
        r.lines.append("passed. Both include the stop-after pause of steps 6-8 here; the timing lines above give "
                       "each segment.")

    def _step10(self, r):
        self._fl(r, "verify-log")
        seq = flip_one_byte(self.engine.audit_log_path())
        r.lines.append("flipped one byte of the ACCESS_BLOCKED event (seq %d) in log/audit.jsonl" % seq)
        self._fl(r, "verify-log")


def flip_one_byte(path: str) -> int:
    """Demo step 10, as scripts/demo.sh: one digit of the ACCESS_BLOCKED event's real_time."""
    with open(path, "rb") as f:
        lines = f.read().split(b"\n")
    i = next(n for n, l in enumerate(lines) if b'"event_type":"ACCESS_BLOCKED"' in l)
    line = bytearray(lines[i])
    j = line.index(b'"real_time":') + len(b'"real_time":')
    line[j] = ord("1") if line[j] != ord("1") else ord("2")
    lines[i] = bytes(line)
    with open(path, "wb") as f:
        f.write(b"\n".join(lines))
    return json.loads(lines[i].decode(errors="replace").split(',"real_time"')[0] + "}")["seq"]


def transcript(results: list[StepResult]) -> list[str]:
    """The full demo.sh output for steps 1..10."""
    out = list(HEADER)
    for r in results:
        out += ["", "== Step %d: %s" % (r.step, r.title)] + r.lines
    return out + FOOTER
