# Timing paths

naja-schematic shows the paths a static timing engine reports, whichever
engine it is: the viewer lists them in its **Timing** tab and draws the one
picked, across the modules it goes through, each cell shaded and each net
labeled by its delay. It runs no timing analysis, reads no engine's report
format, and depends on no engine. An engine is connected by turning its
report into the JSON below, which names pins as the engine prints them.

## The format

```json
{
  "unit": "ns",
  "source": "my engine, setup, tt corner",
  "separator": "/",
  "show": 0,
  "paths": [
    { "slack": -0.12, "group": "clk", "check": "setup",
      "points": [
        {"pin": "r0/CK", "arrival": 0.00, "edge": "rise"},
        {"pin": "r0/Q",  "arrival": 0.20, "edge": "rise", "slew": 0.04, "load": 0.003},
        {"pin": "u1/A",  "arrival": 0.21, "edge": "rise"},
        {"pin": "u1/Y",  "arrival": 0.29, "edge": "fall"},
        {"pin": "r1/D",  "arrival": 0.30, "edge": "fall"} ] } ]
}
```

Only `paths` and each path's `points` are needed; a bare array of paths is
accepted too.

| Field | Meaning |
| --- | --- |
| `unit` | The times' unit, shown next to them. Values are never converted |
| `source` | Free text shown in the tab: the engine, the corner, ... |
| `separator` | What joins the names in `pin` (default `/`) |
| `show` | The index of the path drawn first (default 0); `null`: none |
| `slack`, `group`, `check`, `name` | Of a path. A negative slack is a violation |
| `startpoint`, `endpoint` | Of a path, for display (default: its first and last pins) |
| `points` | The pins the path goes through, from start to end |
| `arrival` | Of a point: the time at that pin |
| `delay` | Of a point: since the point before (default: the arrivals' difference) |
| `slew`, `load`, `edge` | Of a point, shown as given (`edge`: `"rise"`, `"fall"`) |

Numbers must be finite. Loads have no unit here; say it in `source` if it
matters.

### Naming a pin

A point is a flat name, `"u1/u2/A[3]"` (or `{"pin": "u1/u2/A[3]"}`), or ids or
names as everywhere else in naja-schematic: `id_path` or `path`, `term_id` or
`terminal`, and `bit`.

A flat name is matched against the design, never split blindly: a separator
ends a name only where an instance of that name exists, so names that
contain it are found, whether or not the engine escapes it with a backslash.
`:` before the terminal is read too. A name that fits several pins is an
error: give its ids.

Engines differ in the pins they list. All of these work:

- every pin, or only the cells' outputs, or only their inputs: the missing
  pin is found from the connection between the two cells;
- a module's own pins in between;
- the clock pin of the first register, from which its delay is counted. The
  clock's net isn't drawn.

## Showing paths

| | |
| --- | --- |
| Desktop app | `--timing paths.json [--timing-path N]`, *File > Load Timing Paths JSON...* |
| Browser | `naja-schematic --verilog d.v --liberty c.lib --timing paths.json [--timing-path N] --open` |
| Python | `timing_paths(paths, show=0)` on `ViewerServer` and a notebook's `Schematic`; `show(timing=paths)` |
| SVG, PNG | `export_svg(timing=paths, timing_path=0)`; `--timing` with `naja-schematic render` or the desktop app's `--export`/`--png` |

`--timing-path` counts from 1, as the tab does; Python indices from 0.

The Python side resolves every pin before anything is shown: `ValueError`
names the first that isn't in the design. The desktop window draws what it
can and reports the rest in the tab and the Log; its exports fail instead.
Paths are kept across reloads and dropped with the design
(`design_changed(timing=...)` gives the new one's).

In the tab, a click on a path draws it in place of the view; a click on a pin
selects its cell, a double-click goes to it. The path is a trace like any
other: the Traces tab can hide, color or remove it, and the delays go with
it. A `style()` color, fill or label wins over the delays'.

A cell's shade is its share of the path's slowest cell, from the `delay` of
its output pin. When an engine leaves input pins out, that delay includes the
wire into the cell.

## Protocol

`timing_paths_response` is a host's push: the document above plus
`"response"`. For the path to draw, the viewer sends its points and the host
answers with the nets:

```json
{ "request": "trace_path", "trace_id": 5, "separator": "/",
  "points": [ {"pin": "r0/Q"}, {"id_path": [3], "term_id": 0} ] }

{ "response": "trace_path_response", "trace_id": 5,
  "equipotentials": [ ... ],     // as a trace_driver_response's, endpoint first
  "points": [                    // one per point asked
    {"found": true, "id_path": [0], "path": ["r0"], "term_id": 2, "terminal": "Q",
     "model": "DFF", "driver": true},
    {"found": false, "message": "no pin u9/A in the design"} ],
  "gaps": [3] }                  // points nothing in the design leads on from
```

Each net holds its drivers and only the receivers the path goes on through.
Both hosts answer it: `_handle_trace_path()` in `protocol.py`,
`buildTracePathResponse()` in `LocalSNLProvider.cpp`; shared cases in
`tests/data/timing_path_protocol_cases.json`.

## Connecting an engine

`demo/timing/` is an example: one file drives the engine as a separate
program and turns its path report into this format. For another engine, only
that file changes.
