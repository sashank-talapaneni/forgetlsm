"""The bridge's handle on one `forgetlsm session` process (ADR-20, ADR-24).

Every call sends one CLI command line (a JSON array of words, always prefixed with
"--json") and reads the response line and the "@@end RC" terminator. The response carries
both the structured result and the CLI's exact text, so the presenter mode can show what
the CLI prints. The bridge never reads RocksDB or key files; the only files it touches are
the key directory listing (names only, demo step 8) and the audit log byte flip of demo
step 10, both exactly as scripts/demo.sh does.
"""
from __future__ import annotations

import json
import os
import shlex
import shutil
import subprocess
import threading
from dataclasses import dataclass, field


@dataclass
class EngineConfig:
    binary: str
    workdir: str
    clock: str = "sim"
    encrypt: str = "on"
    cleanup: str = "prioritized"
    sim_start: str = "2027-01-01"
    cleanup_deadline_s: int = 120     # live demo: presenter pauses must not miss D_cleanup (ADR-30)

    @property
    def db(self) -> str:
        return os.path.join(self.workdir, "db")

    @property
    def keys(self) -> str:
        return os.path.join(self.workdir, "keys")

    @property
    def log(self) -> str:
        return os.path.join(self.workdir, "log")

    def argv(self) -> list[str]:
        return [self.binary, "--db", self.db, "--keys", self.keys, "--log", self.log, "--clock", self.clock,
                "--encrypt", self.encrypt, "--cleanup", self.cleanup, "--sim-start", self.sim_start,
                "--cleanup-deadline-s", str(self.cleanup_deadline_s), "session"]


@dataclass
class Reply:
    """One command's response: the engine envelope plus the CLI view of it."""
    command: str                      # "forgetlsm <words>" as typed (directories omitted)
    rc: int                           # CLI exit status: 0 OK, 1 engine status, 2 usage
    ok: bool
    status: str                       # OK, NOT_FOUND, ERASED, ..., USAGE
    message: str
    text: str                         # exactly what the CLI prints
    result: object = None
    extra: dict = field(default_factory=dict)

    def to_dict(self) -> dict:
        d = {"command": self.command, "rc": self.rc, "ok": self.ok, "status": self.status,
             "message": self.message, "text": self.text, "result": self.result}
        d.update(self.extra)
        return d


class EngineError(RuntimeError):
    pass


class Engine:
    """Thread-safe: one command at a time, in order."""

    def __init__(self, config: EngineConfig):
        self.config = config
        self._lock = threading.RLock()
        self._proc: subprocess.Popen | None = None

    # -- lifecycle --------------------------------------------------------------------
    def start(self) -> None:
        with self._lock:
            if self._proc and self._proc.poll() is None:
                return
            os.makedirs(self.config.workdir, exist_ok=True)
            self._proc = subprocess.Popen(self.config.argv(), stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                          stderr=subprocess.STDOUT, text=True, bufsize=1)

    def stop(self) -> None:
        with self._lock:
            if not self._proc:
                return
            try:
                self._proc.stdin.close()
                self._proc.wait(timeout=60)
            except (OSError, subprocess.TimeoutExpired):
                self._proc.kill()
                self._proc.wait()
            self._proc = None

    def restart(self) -> None:
        """Stop and start the engine: a real restart with recovery from disk."""
        with self._lock:
            self.stop()
            self.start()

    def reset(self) -> None:
        """Fresh, empty directories (presenter Restart)."""
        with self._lock:
            self.stop()
            shutil.rmtree(self.config.workdir, ignore_errors=True)
            self.start()

    @property
    def command_lock(self):
        """Held while a command runs; the tamper demo holds it while it copies the log."""
        return self._lock

    @property
    def running(self) -> bool:
        return self._proc is not None and self._proc.poll() is None

    # -- commands ---------------------------------------------------------------------
    def run(self, *words: str) -> Reply:
        words = [str(w) for w in words]
        command = "forgetlsm " + " ".join(words)
        with self._lock:
            if not self.running:
                raise EngineError("the engine is not running")
            try:
                self._proc.stdin.write(json.dumps(["--json", *words]) + "\n")
                self._proc.stdin.flush()
            except OSError as e:
                raise EngineError("cannot write to the engine: %s" % e) from e
            lines = []
            while True:
                line = self._proc.stdout.readline()
                if line == "":
                    raise EngineError("the engine stopped unexpectedly: " + " | ".join(lines[-3:]))
                line = line.rstrip("\n")
                if line.startswith("@@end "):
                    rc = int(line.split()[1])
                    break
                lines.append(line)
        if lines:
            try:
                env = json.loads(lines[0])
                return Reply(command, rc, env["ok"], env["status"], env["message"], env["text"], env["result"])
            except (ValueError, KeyError):
                pass
        text = "\n".join(lines)
        msg = text[len("usage error: "):] if text.startswith("usage error: ") else text
        return Reply(command, rc, False, "USAGE", msg, text)

    # -- files the demo looks at (names and one byte only) ----------------------------
    def key_files(self) -> list[str]:
        try:
            return sorted(os.listdir(self.config.keys))
        except FileNotFoundError:
            return []

    def audit_log_path(self) -> str:
        return os.path.join(self.config.log, "log", "audit.jsonl")


def shell_command(words: list[str]) -> str:
    """A copy-pasteable form of a command line (for the UI's copy button)."""
    return "forgetlsm " + " ".join(shlex.quote(w) for w in words)
