#!/usr/bin/env python3
"""A static timing engine's worst paths in the viewer's Timing tab (see
README.md).

    python demo/timing/timing_demo.py --engine path/to/engine --open
"""

import argparse
import json
import logging
import os
import pathlib
import shutil
import sys
import threading

from naja_schematic import ViewerServer
from naja_schematic.server import build_arg_parser, load_design

from engine import EngineError, TimingEngine

DESIGNS = pathlib.Path(__file__).resolve().parent.parent / "designs"


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--engine", default=os.environ.get("NAJA_TIMING_ENGINE"),
                        help="the timing engine's executable (default: $NAJA_TIMING_ENGINE)")
    parser.add_argument("--verilog", default=DESIGNS / "tinyrocket.v.gz")
    parser.add_argument("--liberty", nargs="+",
                        default=[DESIGNS / "sky130_fd_sc_hd__tt_025C_1v80.lib.gz"])
    parser.add_argument("--clock", default="clock", help="the clock's port")
    parser.add_argument("--period", type=float, default=12.0, help="in ns (default: 12)")
    parser.add_argument("--paths", type=int, default=100,
                        help="how many paths, one per endpoint (default: 100)")
    parser.add_argument("--json", metavar="FILE",
                        help="write the paths to FILE, for `naja-schematic --timing`, and exit")
    parser.add_argument("--port", type=int, default=0, help="the viewer's (default: a free one)")
    parser.add_argument("--open", action="store_true", help="open the viewer in a browser")
    args = parser.parse_args()
    logging.basicConfig(level=logging.INFO, format="%(message)s")
    if not args.engine or not shutil.which(args.engine):
        parser.error("no timing engine: give --engine or set NAJA_TIMING_ENGINE (README.md)")

    top = load_design(build_arg_parser().parse_args(
        ["--verilog", str(args.verilog), "--liberty", *map(str, args.liberty)]))
    engine = TimingEngine(args.engine, args.liberty, args.verilog, top.getName())
    try:
        engine.constrain(args.clock, args.period)
        timing = engine.paths(args.paths)
    except EngineError as e:
        raise SystemExit(f"the timing engine: {e}")
    finally:
        engine.close()
    if args.json:
        pathlib.Path(args.json).write_text(json.dumps(timing, indent=1), encoding="utf-8")
        return
    with ViewerServer(port=args.port) as server:
        server.view_options(instance_label="both")
        server.timing_paths(timing)
        print(f"Timing demo: {server.url}  (Ctrl+C to stop)", flush=True)
        if args.open:
            server.open_browser()
        try:
            threading.Event().wait()
        except KeyboardInterrupt:
            pass


if __name__ == "__main__":
    sys.exit(main())
