#!/usr/bin/env python3
"""Write docs/nosql/operations.md: eight RocksDB-side operations through the forgetlsm CLI, each
with the exact command and its real output from a fresh run (new temporary directories,
configuration D, simulated clock). Nothing in the output blocks is typed by hand.

  python3 scripts/nosql_ops.py          (needs build/src/cli/forgetlsm; make build)

Every command is a separate one-shot `forgetlsm` process that opens the RocksDB directory,
runs one command and exits, so each output also shows that state survives a restart.
IDs (record, hold, request, token) are read from `--json` replies of earlier commands.
"""
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BIN = os.path.join(ROOT, "build", "src", "cli", "forgetlsm")
OUT = os.path.join(ROOT, "docs", "nosql", "operations.md")


def mask(text):
    """Replace the user's home folder with /home/user so the page carries no user name."""
    home = os.path.expanduser("~").rstrip("/")
    if home and home != "/":
        text = text.replace(home + "/", "/home/user/")
    return re.sub(r"/home/(?!user/)[^/\s,)]+/", "/home/user/", text)


class Cli:
    def __init__(self, work):
        self.dirs = ["--db", os.path.join(work, "db"), "--keys", os.path.join(work, "keys"),
                     "--log", os.path.join(work, "log"), "--clock", "sim"]
        self.work = work

    def run(self, *args, flags=()):
        p = subprocess.run([BIN, *self.dirs, *flags, *args], capture_output=True, text=True)
        shown = " ".join(["forgetlsm", *flags, *(a if " " not in a and "{" not in a else "'%s'" % a for a in args)])
        out = mask((p.stdout + p.stderr).rstrip("\n"))
        if p.returncode:
            out += "\n(exit %d)" % p.returncode
        return "$ %s\n%s" % (shown, out)

    def json(self, *args):
        p = subprocess.run([BIN, *self.dirs, "--json", *args], capture_output=True, text=True)
        return json.loads(p.stdout.splitlines()[0])

    def keys(self):
        names = sorted(os.listdir(os.path.join(self.work, "keys"))) if os.path.isdir(os.path.join(self.work, "keys")) else []
        return "$ ls keys/\n" + ("\n".join(names) if names else "(empty)")


def block(*parts):
    return "```text\n" + "\n".join(parts) + "\n```\n"


def main():
    if not os.access(BIN, os.X_OK):
        sys.exit("nosql_ops.py: %s not found; run make build" % BIN)
    work = tempfile.mkdtemp(prefix="fl_nosql_")
    try:
        c = Cli(work)
        s = {}
        CGPA = '{"field":"cgpa","value":8.1}'
        s[1] = block(c.run("clock", "show"),
                     c.run("insert", "--ext", "S000101", "--valid-from", "2027-01-01", "--retention-until", "2027-03-31",
                           "--payload", CGPA),
                     c.run("describe", "S000101"))
        d = c.json("describe", "S000101")["result"]
        rec, token = d["records"][0]["record_id"], d["token"]
        s[2] = block(c.run("clock", "advance", "--to", "2027-02-10"),
                     c.run("correct", "--ext", "S000101", "--record", rec, "--valid-from", "2027-02-01",
                           "--payload", '{"field":"cgpa","value":8.4}'))
        s[3] = block(c.run("read", "--mode", "bitemporal", "--ext", "S000101", "--record", rec, "--v", "2027-02-05", "--k", "2027-02-01"),
                     c.run("read", "--mode", "bitemporal", "--ext", "S000101", "--record", rec, "--v", "2027-02-05", "--k", "2027-02-11"),
                     c.run("read", "--mode", "known", "--ext", "S000101", "--record", rec, "--k", "2027-02-01"),
                     c.run("read", "--mode", "valid", "--ext", "S000101", "--record", rec, "--v", "2027-01-15"),
                     c.run("read", "--mode", "current", "--ext", "S000101", "--record", rec))
        s[4] = block(c.run("read", "--mode", "history", "--ext", "S000101", "--record", rec))
        s[5] = block(c.run("retention", "set", "--ext", "S000101", "--record", rec, "--until", "2027-04-30"),
                     c.run("describe", "S000101"))
        s[6] = block(c.run("hold", "place", "--ext", "S000101", "--scope", "SUBJECT"),
                     c.run("describe", "S000101"))
        hold = c.json("describe", "S000101")["result"]["holds"][0]["hold_id"]
        req_out = c.run("erase", "request", "S000101")
        req = c.json("erase", "list")["result"]["requests"][0]["request_id"]
        s[7] = block(req_out, c.run("erase", "status", req), c.keys(),
                     c.run("hold", "release", hold),
                     c.run("clock", "advance", "--to", "2027-05-01", flags=("--hold-cleanup",)),
                     c.run("erase", "status", req, flags=("--hold-cleanup",)),
                     c.keys(),
                     c.run("read", "--mode", "current", "--ext", "S000101", "--record", rec, flags=("--hold-cleanup",)),
                     c.run("token-status", token, flags=("--hold-cleanup",)))
        s[8] = block(c.run("inspect-files", token, flags=("--hold-cleanup",)),
                     c.run("erase", "status", req),
                     c.run("log", "events", "--after-seq", "12", flags=("--json",)),
                     c.run("inspect-files", token),
                     c.run("verify-log"))
    finally:
        shutil.rmtree(work, ignore_errors=True)

    doc = open(os.path.join(ROOT, "docs", "nosql", "operations.template.md")).read()
    for n, text in s.items():
        doc = doc.replace("<!-- output %d -->\n" % n, text)
    os.makedirs(os.path.dirname(OUT), exist_ok=True)
    open(OUT, "w").write(doc)
    print("wrote %s (%d operations)" % (os.path.relpath(OUT, ROOT), len(s)))


if __name__ == "__main__":
    main()
