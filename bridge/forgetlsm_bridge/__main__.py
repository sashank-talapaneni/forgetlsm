"""python -m forgetlsm_bridge [--bin PATH] [--workdir DIR] [--keep] [--host H] [--port P]

Starts `forgetlsm session` (config D, simulated clock by default) and serves the API.
Without --keep the work directory is emptied first, so the demo starts fresh.
"""
from __future__ import annotations

import argparse
import os

import uvicorn

from .app import ROOT, create_app
from .engine import EngineConfig


def main() -> None:
    p = argparse.ArgumentParser(prog="forgetlsm_bridge")
    p.add_argument("--bin", default=os.path.join(ROOT, "build", "src", "cli", "forgetlsm"))
    p.add_argument("--workdir", default=os.path.join(ROOT, "bridge", "work"))
    p.add_argument("--keep", action="store_true", help="keep the existing directories")
    p.add_argument("--clock", choices=["sim", "real"], default="sim")
    p.add_argument("--encrypt", choices=["on", "off"], default="on")
    p.add_argument("--cleanup", choices=["prioritized", "background"], default="prioritized")
    p.add_argument("--host", default="127.0.0.1")
    p.add_argument("--port", type=int, default=8765)
    a = p.parse_args()
    if not os.access(a.bin, os.X_OK):
        p.error("%s is not executable; run make build" % a.bin)
    cfg = EngineConfig(a.bin, os.path.abspath(a.workdir), a.clock, a.encrypt, a.cleanup)
    uvicorn.run(create_app(cfg, fresh=not a.keep), host=a.host, port=a.port, log_level="warning")


if __name__ == "__main__":
    main()
