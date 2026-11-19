"""Tamper demo on a copy of the audit log (Prompt 18, ADR-27 item 5).

The real log is never written. The bridge copies the log directory (checkpoint first, then
the log, until both are stable) to a fresh temporary folder, verifies the copy, changes one
byte of one event in the copy and verifies it again. Each verify is a separate one-shot
`forgetlsm verify-log` whose --log points at the copy (with an empty temporary database and
key directory), so the engine's own verifier reports the broken link. The folder is deleted
afterwards.
"""
from __future__ import annotations

import hashlib
import json
import os
import shutil
import subprocess
import tempfile


class TamperError(Exception):
    def __init__(self, code: str, message: str):
        super().__init__(message)
        self.code = code
        self.message = message


def sha256_file(path: str) -> str | None:
    try:
        with open(path, "rb") as f:
            return hashlib.sha256(f.read()).hexdigest()
    except FileNotFoundError:
        return None


def _read(path: str) -> bytes | None:
    try:
        with open(path, "rb") as f:
            return f.read()
    except FileNotFoundError:
        return None


def copy_log(log_dir: str, dest: str) -> int:
    """Copy <log_dir>/{checkpoint/checkpoint, log/audit.jsonl, sim_clock} to dest. Returns the event count.

    The checkpoint is written after each append, so it is read first and again after the
    log: an unchanged checkpoint means the log copy holds every event it names.
    """
    cp_path = os.path.join(log_dir, "checkpoint", "checkpoint")
    log_path = os.path.join(log_dir, "log", "audit.jsonl")
    for _ in range(20):
        cp1 = _read(cp_path)
        log = _read(log_path)
        cp2 = _read(cp_path)
        if cp1 == cp2:
            break
    else:
        raise TamperError("LOG_BUSY", "The audit log kept changing while it was copied; try again.")
    if not log:
        raise TamperError("NO_EVENTS", "The audit log has no events yet, so there is nothing to tamper with.")
    os.makedirs(os.path.join(dest, "log"))
    os.makedirs(os.path.join(dest, "checkpoint"))
    with open(os.path.join(dest, "log", "audit.jsonl"), "wb") as f:
        f.write(log)
    if cp1 is not None:
        with open(os.path.join(dest, "checkpoint", "checkpoint"), "wb") as f:
            f.write(cp1)
    clock = _read(os.path.join(log_dir, "sim_clock"))
    if clock is not None:
        with open(os.path.join(dest, "sim_clock"), "wb") as f:
            f.write(clock)
    return sum(1 for line in log.split(b"\n") if line.strip())


def flip_one_byte(path: str, seq: int) -> str:
    """Change one digit of event `seq`'s real_time (the JSON stays valid). Returns what changed."""
    with open(path, "rb") as f:
        lines = f.read().split(b"\n")
    for i, raw in enumerate(lines):
        try:
            e = json.loads(raw)
        except ValueError:
            continue
        if isinstance(e, dict) and e.get("seq") == seq:
            line = bytearray(raw)
            key = b'"real_time":'
            j = line.find(key)
            if j < 0:
                break
            j += len(key)
            old = chr(line[j])
            line[j] = ord("1") if line[j] != ord("1") else ord("2")
            lines[i] = bytes(line)
            with open(path, "wb") as f:
                f.write(b"\n".join(lines))
            return "changed the first digit of real_time in event %d (%s) from %s to %s" % (
                seq, e.get("event_type", "?"), old, chr(line[j]))
    raise TamperError("CANNOT_EDIT", "Event %d is not a readable JSON line in the copy, so no byte was changed." % seq)


def verify_copy(binary: str, root: str) -> dict:
    """One-shot `forgetlsm verify-log` on the copy; the reply in the bridge's usual shape."""
    words = ["--db", os.path.join(root, "db"), "--keys", os.path.join(root, "keys"), "--log",
             os.path.join(root, "log"), "--clock", "sim"]
    p = subprocess.run([binary, *words, "--json", "verify-log"], capture_output=True, text=True, timeout=120)
    command = "forgetlsm " + " ".join(words + ["verify-log"])
    try:
        env = json.loads(p.stdout.strip().split("\n")[0])
        return {"command": command, "rc": p.returncode, "ok": env["ok"], "status": env["status"],
                "message": env["message"], "text": env["text"], "result": env["result"]}
    except (ValueError, KeyError, IndexError):
        text = (p.stdout + p.stderr).strip()
        return {"command": command, "rc": p.returncode, "ok": False, "status": "USAGE", "message": text,
                "text": text, "result": None}


def run(binary: str, log_dir: str, seq: int | None, prepare=None) -> dict:
    """The whole demo. `prepare` (optional) wraps the copy step, e.g. to pause the engine."""
    real = os.path.join(log_dir, "log", "audit.jsonl")
    root = tempfile.mkdtemp(prefix="forgetlsm-tamper-")
    try:
        before_hash = sha256_file(real)
        if prepare is None:
            count = copy_log(log_dir, os.path.join(root, "log"))
        else:
            with prepare():
                count = copy_log(log_dir, os.path.join(root, "log"))
        if seq is None:
            seq = (count + 1) // 2
        if not 1 <= seq <= count:
            raise ValueError("seq")
        before = verify_copy(binary, root)
        change = flip_one_byte(os.path.join(root, "log", "log", "audit.jsonl"), seq)
        after = verify_copy(binary, root)
        return {"copy": root, "events": count, "seq": seq, "change": change, "before": before, "after": after,
                "real_log_sha256": {"before": before_hash, "after": sha256_file(real)}}
    finally:
        shutil.rmtree(root, ignore_errors=True)
