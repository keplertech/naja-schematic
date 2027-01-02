# Timing demo

A static timing engine's worst paths in the viewer, on the live demo's
tinyRocket: the Timing tab lists them, the one picked is drawn on the
schematic with its delays (see [Timing paths](../../docs/timing_paths.md)).

## Running it

```bash
pip install najaeda naja-schematic
python demo/timing/timing_demo.py --engine path/to/engine --open
```

The engine is a separate program, neither included nor linked: an
open-source static timing analyzer with a Tcl shell and JSON path reports
(`report_checks -format json`). `$NAJA_TIMING_ENGINE` can name it instead of
`--engine`. `--verilog`, `--liberty`, `--clock` and `--period` choose another
design: gate-level Verilog, one clock.

`--json paths.json` writes the paths instead, for `--timing` of the desktop
app, `naja-schematic` or `naja-schematic render`.

## How it works

- `engine.py`: the engine as a child process, commands on its stdin, its path
  report turned into naja-schematic's format. The only file to change for
  another engine.
- `timing_demo.py`: loads the design, times it, and hands the paths to
  `ViewerServer.timing_paths()`.

Limits: cell delays only (the netlist isn't placed, so wires have no delay),
setup paths, one corner, an ideal clock.
