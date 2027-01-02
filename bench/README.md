# Benchmarks

`SchematicBench.cpp` measures the schematic with Google Benchmark, through
the viewer's own headless path (`HeadlessView`: the app's font, the
schematic panel alone, no window), on a synthetic sheet held in memory --
no naja, SDL or GL:

- `BM_LayOutSheet/N`: a sheet of N 2-input gates laid out from nothing
  (placement, routing, drawing), as when it's first shown;
- `BM_RedrawSheet/N`: a frame of that sheet already shown, nothing
  changed -- what every frame costs while the view is panned, zoomed or
  hovered;
- `BM_RedrawZoomedIn/N`: the same, zoomed in on a sixth of the sheet's
  width and height at its center -- reading part of a large sheet, where
  only what's on the canvas should be drawn;
- `BM_ExportSvg/N`: File > Export Schematic as SVG of it.

N is 250, the most a top view or an opened instance shows
(`kMaxTopViewInstances`), and 1000. The sheet (`makeSheet()`) is the same
on every platform: 16 input ports, each gate reading two of the 40 signals
made last, the last 8 gates driving output ports. Each benchmark checks
every gate is drawn before it measures, and fails otherwise.

`TreeBench.cpp` measures the netlist tree on a large flat level, as a
gate-level netlist has (a module of a hundred thousand cells and as many
nets), with the host's replies handed to the viewer's own message handling
and the panels drawn by `HeadlessView::frame()`:

- `BM_ReceiveTreeLevel/N`: a `primitives_response` of N cells of 8 models
  (its `models` table) received --
  parsed and its rows made -- as when a large module is opened in the tree;
- `BM_DrawTreeLevel/N`: a frame of the tree with that level open;
- `BM_DrawSelectionPanel/N`: a frame of the selection panel listing an
  instance with N nets;
- `BM_DrawSelectedCell/N`: a frame of the selection panel showing one cell
  of a level of N.

Each checks the rows are there before it measures.

`TraceBench.cpp` measures an RTL trace, as a page's start trace shows
one: a `trace_driver_response` handed to the viewer's own message
handling, then laid out and drawn headless with its module frames. The
reply is synthetic, in the host's format: the cone of a core's sleep
output, an inverter and a 4-input OR at the top fed by a flop, two inputs
and an interrupt-pending signal from two modules down, where it's the
reduction OR of an N-bit word (N - 1 two-input ORs in a tree) reading a
word-level AND of a top-level input bus (through two module ports) and a
register in a module one level further down. Every net carries its
`graph`, so it's drawn as frame pins. The OR tree is what elaborating one
SystemVerilog statement makes, what grouping RTL expressions collapses
(`src/ExpressionGroups.h`): its gates share the reduction's source range,
the root's also the whole assignment's.

- `BM_ReceiveTrace/N`: the reply parsed and its nets added to the view;
- `BM_LayOutTrace/N`: the trace laid out from nothing (placement,
  routing, frames, drawing), as when it's first shown;
- `BM_RedrawTrace/N`: a frame of it already shown, nothing changed;
- `BM_LayOutTraceGrouped/N`, `BM_RedrawTraceGrouped/N`: the same two with
  View > Group RTL Expressions on, the leaves flagged `has_sources` and
  `get_source_ranges` answered at once (as a host in the page does), so
  the OR tree is one expression box from the first frame;
- `BM_ExpandExpression/N`: that box expanded into its gates in place,
  then collapsed back: two frames, each laid out again.

N is 18 (76 nets, as the live demo's RTL start trace) and 64 (260 nets,
under the host's 500-net trace cap). Each checks every leaf (or, grouped,
the box and every leaf outside it) is drawn in its frames before it
measures.

`OpenInstanceBench.cpp` measures a hierarchical instance opened (its box's
"+") when it holds few instances but wide buses, where what each bit costs
counts, not each gate: a pipeline of 5 boxes passing an N-bit bus from one
to the next, plus an N-bit bus from the first to all the others, the
module's clock and a constant. The `instance_view_response` is synthetic,
answered at once:

- `BM_OpenInstance/N`: the instance opened from a fresh view: its contents
  parsed, joined to the nets shown, laid out and drawn;
- `BM_RedrawOpenedInstance/N`: a frame of it already open, nothing changed.

N is 128 and 1024 (770 and 6146 nets): a cost growing with the square of a
bus's width shows as more than 8 times between the two. Each checks that
every box and every whole bus is drawn in the instance's frame before it
measures.

## The Python host

The benchmarks above hold no host, so they don't see what answering a
request costs. `python/benchmarks/` does, for the Python host, with
pytest-codspeed, on the same kind of module built with najaeda's raw API:

- `test_open_instance[N]`: the `load_instance_view` reply of that module;
- `test_resolve_instance[N]`: the `resolve_instance` reply of one of its
  boxes, listing its 4N + 1 pins.

The C++ host (`LocalSNLProvider`) isn't measured: it needs all of naja
built. It answers with the same algorithms.

```sh
pip install -r python/benchmarks/requirements.txt
cd python && python -m pytest benchmarks   # checks the replies, no timing
```

## Running them

With an installed Google Benchmark (e.g. `brew install google-benchmark`):

```sh
cmake -S . -B ../naja-schematic-build/bench -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DNAJA_SCHEMATIC_RENDER_ONLY=ON -DNAJA_SCHEMATIC_BENCHMARKS=ON
cmake --build ../naja-schematic-build/bench --target schematic_bench
../naja-schematic-build/bench/bench/schematic_bench
```

`NAJA_SCHEMATIC_RENDER_ONLY` keeps the build to the headless sources (only
the imgui and ImGuiColorTextEdit submodules are needed); the benchmarks
also build alongside the native targets with `-DNAJA_SCHEMATIC_BENCHMARKS=ON`
alone.

## CodSpeed

`.github/workflows/codspeed.yml` measures them (the viewer's in its
`codspeed` job, the Python host's in `codspeed-host`) in CodSpeed's CPU
simulation on every pull request and push to `main`, and reports each pull
request's change against `main`. The viewer's are built with
`-DNAJA_SCHEMATIC_BENCHMARK_CODSPEED=ON -DCODSPEED_MODE=simulation`, which
fetches the pinned CodSpeed build of Google Benchmark (the same version
naja uses); run directly, that binary only checks that every benchmark
runs, measurements need the CodSpeed runner. Uploads need no token (public
repository), fork pull requests included.

Simulation counts the work done, cache effects included, rather than
timing a shared runner, so results are stable from run to run; its times
aren't elapsed times and can't be compared with a local run. Its
check (`CodSpeed Performance Analysis`) and the two jobs are among `main`'s
required checks, so a regression blocks the pull request. Keep the compiler, build
type and CodSpeed versions unchanged when comparing revisions: changing
them may need a new baseline.
