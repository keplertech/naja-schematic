# CLAUDE.md

This file provides guidance to AI coding agents (Claude Code, Codex, and others)
when working with code in this repository.

## Project overview

naja-schematic is a C++20 ImGui-based netlist viewer/schematic browser for the
[naja](https://github.com/najaeda/naja) SNL netlist data model. It builds to two
distinct targets from the same core sources (see Architecture below): a native
desktop app and a WASM app that runs in a browser or a VSCode webview.

## Vision: part of an AI RTL-diagnosis loop

naja-schematic exists to make **AI-generated diagnosis reports on RTL/netlists
visually inspectable by a human**, not to be a general-purpose EDA schematic
viewer. The target workflow it serves:

1. An AI agent (e.g. Claude) edits/manipulates RTL, optionally using
   **naja-scope** (`https://github.com/najaeda/naja-scope`) — an MCP server,
   sibling to this repo on the same naja/SNL base, that lets an agent query a
   netlist (connectivity, hierarchy, fan-in/fan-out) without pasting RTL into
   context. It has no GUI and produces no files — it's a query layer for
   agents, not a diagnosis/report source.
2. Changes are checked with **kepler-formal**
   (`https://github.com/keplertech/kepler-formal`) — an LEC/SEC equivalence
   checker that operates on Verilog/SystemVerilog and, notably, **speaks the
   Naja interchange format directly**. Its output today is exit codes plus
   text/log reports (miter logs, `boundary_terms.txt`, `skipped_*.txt`); there
   is **no structured/JSON diagnosis format published yet** anywhere in this
   ecosystem, and internal instance/net names aren't guaranteed stable across
   designs in its SEC diagnostics (only top-level terminal names are).
3. **naja-schematic** is meant to be the visualization endpoint, but the
   report hand-off format from kepler-formal doesn't exist yet — building it
   is part of closing this loop, not something to assume is already there.

This is why ImGui was picked (portability: native + WASM/browser/VSCode
webview, so the viewer can be embedded wherever the loop runs) and why naja/SNL
was picked for netlist representation (kepler-formal already speaks it, so no
netlist-level translation is needed — only a report-level one).

**Integration surface (implemented):** the `diagnosis_response` message type
and its rendering — see "Diagnosis overlay" below — plus, for the native
standalone build, a `--diagnosis <path>` CLI flag (`main_native.cpp`) that
loads a design and a diagnosis JSON in one command, so an external caller
(a script, or naja-agent's skill) can open a fully annotated view without a
human clicking through File > Open .../Load Diagnosis JSON... by hand. This
closes the "opening a view" half of the loop for native builds. The browser
build has the same one-shot launch through the `naja_schematic` Python
package's CLI (`naja-schematic --verilog d.v --diagnosis diag.json --open`,
see "Python package" below), and notebooks get it through
`naja_schematic.show(diagnosis=...)`. What's still missing upstream either way: neither kepler-formal
nor naja-scope emits `diagnosis_response` JSON today, so an adapter that
turns kepler-formal's log/text output into `diagnosis_response` items is the
remaining piece to actually produce the file this flag consumes.

## Building

Clone with submodules (`thirdparty/imgui`, `thirdparty/naja`,
`thirdparty/ImGuiColorTextEdit`) — if already cloned
without them: `git submodule update --init --recursive`.

### Native standalone target (`naja-schematic-standalone`)

Uses CMake presets (`CMakePresets.json`), which pin the compiler to system Apple
Clang so Emscripten on `PATH` doesn't get auto-detected. Build directory lives
*outside* the repo, at `../naja-schematic-build/<preset>`.

```bash
cmake --preset native-debug      # or native-release
cmake --build --preset native-debug
```

Requires SDL2 and OpenGL (e.g. `brew install sdl2`). Pulls in `thirdparty/naja`
as a CMake subdirectory (`naja_nl`, `naja_snl_verilog`, `naja_snl_liberty`,
`naja_snl_systemverilog`, `naja_nl_dump`).

The native target also builds on Linux (see `.github/workflows/native-linux.yml`
for the exact apt package list — boost/capnproto/tbb/SDL2/OpenGL dev headers
plus `zenity`), but not via `CMakePresets.json`: those presets pin
`/usr/bin/cc`/`/usr/bin/c++` specifically to dodge Emscripten-on-PATH
auto-detection on macOS (see WASM section below) and aren't meant for other
platforms — invoke `cmake` directly instead
(`cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug`). File-picker
backend is chosen per-platform in `CMakeLists.txt`: `NativeFileDialog.mm`
(Cocoa/`NSOpenPanel`) on `APPLE`, `NativeFileDialogLinux.cpp` (shells out to
`zenity`) otherwise — both implement the same `NativeFileDialog.h` interface.
Windows has no backend and isn't a supported target.

Run directly, optionally with a netlist to load (dispatched by extension —
`.v` → Verilog, `.sv` → SystemVerilog via slang, `.vhd`/`.vhdl` → VHDL via
naja's experimental frontend (`LocalSNLProvider::loadVHDL()`,
`VHDLConstructor::constructFiles()`; the only kind that takes several
positional files, in any order -- naja resolves the units across them),
otherwise treated as an SNL directory) or named with the Python command's
design options (`--verilog`, `--systemverilog`/`--sv`, `--flist`/`-f`,
`--vhdl`, `--define`/`-D`, `--generic`, and `--open`, a no-op: `DesignArguments.h`, kept in
step with `add_design_arguments()`; an unknown option is an error), `--top <name>` (SystemVerilog/VHDL only:
forces the top module/entity instead of inferring it), `--generic NAME=VALUE`
(VHDL only, repeatable: a generic of the top entity, passed as written to
naja, which checks it; also in File > Open VHDL...), `--liberty <path>`
(repeatable, or several `.lib` after one flag — defines the
primitive cell library, for `.v`, `.sv` and VHDL alike: every loader
calls `LocalSNLProvider::loadLiberty()` into the fresh DB first, and
naja binds the design's instances of those cells to them, SystemVerilog
by exact name, VHDL case-insensitively), a
diagnosis JSON to pre-load (`--diagnosis <path>` — see
`loadDiagnosisFile()` in `AppLogic.cpp`), a style JSON to pre-load
(`--style <path>`, `loadStyleFile()`; see `style_response`), timing paths
(`--timing <path>`, `--timing-path N`, `loadTimingFile()`; see "Timing
paths" under Wire protocol), a UI scale
(`--ui-scale S`, default `$NAJA_SCHEMATIC_UI_SCALE`; see `UiScale` under
Core modules), a color theme (`--theme classic|light|dark`, default
`$NAJA_SCHEMATIC_THEME`; see `Theme` under Core modules), and/or directories to look up
relative source file references in (`--source-root <dir>`, repeatable; see
"Source references" under Wire protocol), path prefixes to rewrite for
files recorded on another machine (`--source-map FROM=TO`, repeatable),
`--yosys-src` (`.v` only:
decode Yosys `(* src *)` attributes into source origins; also a checkbox in
File > Open Verilog...), and `--allow-unknown-designs` (`.v`/`.sv`/VHDL, also
spelled `--allow_unknown_designs`: load an instance of a cell nothing
defines as an unknown cell instead of failing -- see "Unknown cells" under
Wire protocol; off by default, also a checkbox in File > Open Verilog/
SystemVerilog/VHDL...; a failed load without it logs how to use it) — any
order, all optional:

```bash
../naja-schematic-build/native-debug/naja-schematic-standalone [path/to/netlist] [--liberty path/to/cells.lib]... [--diagnosis path/to/diagnosis.json] [--source-root dir]... [--source-map FROM=TO]... [--yosys-src]

# gate-level Verilog + Liberty example:
../naja-schematic-build/native-debug/naja-schematic-standalone design.v --liberty cells.lib
```

**Headless SVG export.** `--export <out.svg>` draws the schematic to a
file and exits, with no window (`HeadlessExport.cpp`, run before any SDL
init). It uses the same requests and `AppLogic` response handling as the
GUI through `HeadlessView` (a backend-less ImGui context with the app's
font, so names are measured the same way, and the schematic panel alone),
then `SchematicView::exportSvg()`. The Python package has the same export
for designs it holds, including primitives defined in Python (see
`render.py` under Python package); both give byte-identical SVG for the
same design and targets. It needs at least
one of these:
- `--focus <json>`: one instance drawn alone with every pin open. Takes a
  list of ids (`[3,7]`, an `id_path`), a list of names (`["u1","u2"]`), or
  an object with `id_path`/`path`. It clears the view, so it's applied
  first. `[]` (the top) draws the top sheet (`load_top_view`, as the GUI
  does on load), its ports only past `kMaxTopViewInstances`, with a
  warning.
- `--trace PIN` (repeatable) draws a fan-in cone (`trace_driver`).
  `--trace-per-bit` splits a bus cone into one color per selected bit.
- `--timing FILE` (`--timing-path N`) draws a timing path, in place of the
  view (not with `--focus`).
- `--net PIN` (also `--equipotential`, repeatable) draws the selected nets
  in one color.

A pin target is `TERM` or `INST:TERM`, optionally with `[BIT]` or an
inclusive range `[FIRST:LAST]`. JSON targets have `path` or `id_path`,
`terminal` or `term_id`, and optional `bit` or `bits: [first, last]`.
Omitting the selector selects the scalar or whole bus. Ranges follow the
declared direction. `LocalSNLProvider::termRequest()` resolves the address
and expands ranges to bit indices. The exit code is non-zero, and nothing is written, if the design didn't load,
anything didn't resolve, or there's nothing to draw. `--diagnosis` is
accepted, but tints nothing while `kDiagnosisUIHidden` is set. `--png
<out.png>` (with or instead of `--export`) writes the same drawing as PNG,
`--scale S` pixels per SVG pixel (`SchematicView::exportPng()`, see
`RasterPainter` below). The view-option flags (`--instance-label`,
`--sink-rows`, `--max-sinks`, `--group-by`, `--group-expressions`; see
`view_options` under Wire protocol) apply to the GUI and the export.

```bash
naja-schematic-standalone design.v --liberty cells.lib --export cone.svg \
  --trace '{"terminal":"y"}' --focus '["u1","u2"]'
```

**Scripted demo video.** `--record <script.json>` plays a script of steps
(actions such as traces, opened instances, selection, styles, Show
Sources; a camera on the whole view or on instances by naja id; a cut,
eased move or crossfade from the step before; a duration and a caption)
in a hidden window at a fixed size and time step, and pipes every frame
to `ffmpeg` (H.264, must be on `PATH`), then exits: 0 once the video is
written (`DemoRecorder.cpp`, whose header comment is the script format).
It's how the README's `docs/demo.gif` is made, deterministic and
loopable, with no cursor. It hooks the frame loop through
`AppState::hooks` (`FrameHooks`, empty otherwise) and holds the camera
with `EquipotentialView::setCameraRect()`. `scripts/demo_script.py
OUT_DIR` writes the demo's script, on `scripts/tinyrocket.v` with its two
Liberty files (the command is in its docstring); its ids are naja's, so
re-check them when the design or naja's id assignment changes.

### Headless renderer (`naja-schematic-render`)

The viewer with no window, no SDL/GL and **no naja** (`src/main_render.cpp`
+ `HEADLESS_SOURCES` in `CMakeLists.txt`): what the Python package's
`export_svg()`/`naja-schematic render` run, shipped in the platform wheels.
Built with the native targets, or alone (only imgui and a C++ compiler):

```bash
cmake -S . -B ../naja-schematic-build/render -DCMAKE_BUILD_TYPE=Release -DNAJA_SCHEMATIC_RENDER_ONLY=ON
cmake --build ../naja-schematic-build/render
export NAJA_SCHEMATIC_RENDER=$PWD/../naja-schematic-build/render/naja-schematic-render
```

It's a viewer like the browser one, with the Python host answering its
requests from the live `NLUniverse` -- which is why it exists rather than
dumping the design to naja-if for `--export`: a naja-if dump drops the
modeling primitives built in Python carry (sequential models, clock roles,
LUT truth tables from parameters, so traces stop at the first LUT), and
the native app refuses a snapshot from any other naja build. Transport:
JSON lines on stdin/stdout, strictly alternating -- each line it writes (a
request or notification) gets exactly one line back, a JSON array of
messages (replies, pushes, maybe none). Idle, it sends
`{"request":"render_idle"}`; the answer holds the next drawing's pushes
(`design_changed` to reset, `focus_instance`, `show_net`, `export_svg`),
and closing stdin ends it. An `export_svg` is answered, after the frames
settle, by `svg_exported` (`""` if nothing is drawn). stdout is the
protocol only (fd 1 points at stderr; `Console::Log` is off unless
`NAJA_SCHEMATIC_RENDER_VERBOSE=1`).

### Benchmarks (`schematic_bench`)

`bench/SchematicBench.cpp` (Google Benchmark): a synthetic sheet of N
2-input gates (250, 1000) laid out from nothing (`BM_LayOutSheet`), drawn
again unchanged (`BM_RedrawSheet`, what panning/zooming/hovering cost per
frame; `BM_RedrawZoomedIn`, the same zoomed in on its center) and exported as SVG (`BM_ExportSvg`), through `HeadlessView` with
no naja; and the netlist tree on a gate-level module's flat level
(`bench/TreeBench.cpp`: a level of 10k cells received, frames of the tree
and the selection panel over 100k rows, drawn by `HeadlessView::frame()`); and an RTL trace
(`bench/TraceBench.cpp`: a synthetic `trace_driver_response` across three
modules, a reduction OR tree of 18 or 64 bits, received, laid out and
redrawn with its frames; the same with RTL expressions grouped, its
`get_source_ranges` answered at once; and the reduction's box expanded and
collapsed); and a module of few instances but wide buses opened and
redrawn (`bench/OpenInstanceBench.cpp`). None of them has a host:
`python/benchmarks/` measures the Python host's replies on such a module
(pytest-codspeed, najaeda pinned in its `requirements.txt`).
`-DNAJA_SCHEMATIC_BENCHMARKS=ON` (with `NAJA_SCHEMATIC_RENDER_ONLY`
to build nothing else); `.github/workflows/codspeed.yml` measures them in
CodSpeed's CPU simulation on every pull request and push to `main`
(`-DNAJA_SCHEMATIC_BENCHMARK_CODSPEED=ON`, the pinned library naja uses),
a required check. A change meant to make the schematic
faster should show here; add a benchmark when a new cost appears.
Details: `bench/README.md`.

### WASM target (`naja-schematic`)

Requires Emscripten (`emcmake`/`emrun` on `PATH`). Detected automatically in
`CMakeLists.txt` by matching the compiler name (`em++`), not by a build flag.

```bash
mkdir build-wasm && cd build-wasm
emcmake cmake ..
cmake --build .
emrun --port 8080 naja-schematic.html
```

**In-browser naja** (`-DNAJA_SCHEMATIC_WASM_NAJA=ON`): naja's netlist core
and format readers (its `BUILD_NAJA_NETLIST_ONLY`, the default under
Emscripten: no naja-if, TBB, Cap'n Proto or Python) are linked into the
viewer, and `LocalSNLProvider` answers in the page, with no server or host.
Every object, naja's too, is built with `-fwasm-exceptions` (one exception
model per link); naja needs Boost's headers from a Boost source tree, never a
host include directory (its libc headers would shadow Emscripten's):

```bash
emcmake cmake -S . -B ../naja-schematic-build/wasm-naja -G Ninja \
  -DCMAKE_BUILD_TYPE=Release -DNAJA_SCHEMATIC_WASM_NAJA=ON \
  -DBoost_INCLUDE_DIR=/path/to/boost_1_89_0
cmake --build ../naja-schematic-build/wasm-naja
```

The page names the design before the script loads: `Module.najaFiles`
(in-memory file system path -> URL, fetched before `main()` by
`src/wasm_files_pre.js`) and `Module.najaDesign`
(`{"verilog"|"systemverilog"|"vhdl": paths, "liberty": [paths], "top",
"generics": ["NAME=VALUE"], "allow_unknown_designs", "yosys_src", "trace", "equipotential"}`,
`loadPageDesign()` in `main_wasm.cpp`), loaded synchronously before the
first frame (no `DesignLoader`: no threads in a page without cross-origin
isolation). `trace`/`equipotential` are the first view, drawn instead of
the top sheet (`showPageStart()`): lists of pins as the native
`--trace`/`--equipotential` take them, resolved by
`LocalSNLProvider::termRequest()`, each a colored trace; one that doesn't
resolve logs an error. Any WASM page may also set `Module.najaLayout`
(`{"schematic_share", "left_width"}`, the panel split, as a demo
recording's keys; `applyPageLayout()`), `Module.najaViewOptions` (a
`view_options` object, e.g. `{"group_expressions": true}`, applied before
the first frame; `applyPageViewOptions()`), and `Module.najaOnMessage(json)`,
called with every message the viewer gets, whole (`naja_on_message()` in
`AppMessages.cpp`): the log keeps only each message's first bytes
(`Console::abbreviate()`).
The page around an in-browser naja viewer can also push messages into it,
`Module.deliverMessage(json)` (`JsBridgeProvider::setPushTarget()`: the same
messages a host pushes, e.g. `signal_values_response`), and hears its
notifications (`instance_selected`, `net_selected`) through
`Module.najaOnNotification(json)`.
`LocalSNLProvider::loadSNL()` refuses there. File > Open Verilog/
SystemVerilog/VHDL... are the native dialogs (`NAJA_SCHEMATIC_HAS_NAJA` in
`AppLogic.h` marks a build that links naja); their Browse buttons open the
browser's picker (`BrowserFiles`): it copies the picked files to
`/uploads/<n>/` in the module's file system and hands their paths over a
frame or more later (`browseFiles()` in `AppLogic.cpp`). An flist's relative
paths don't resolve there: pick the sources themselves. No naja-if.

**Live demo** (`demo/`, published to GitHub Pages by
`.github/workflows/pages.yml` from `main`): a landing page and
`viewer.html?design=<id>`, the build's page with `demo/demo.js` run first
to set `Module.najaFiles`/`najaDesign`/`najaLayout` from its design list
and to say in the page's footer what the first view shows. Every design
opens on a start trace (`trace`, a mid-sized fan-in cone across a few
modules: the top sheet of a real design is unreadable).
A design with `waves` (SERV) opens `waves/` instead: the viewer page over
a waveform viewer (Surfer, in its own frame, driven by `waves/bridge.js`),
linked both ways by `waves/waves.js`: the waveform cursor's time puts every
captured net's value on the schematic, a wire clicked reveals its waveform.
`waves/vcd.js` reads the trace and names its signals as naja names nets.
`demo/vscode-serv/` is the same design as a folder for VSCode (its schematic linked to
VaporView), published as `serv-vscode.zip`: only our files are kept there,
`assemble_site.py` adds the RTL, the trace and the notices.
`demo/tour.js` is its guided tour (a step card, opened by itself on a
first visit; explanation only, the canvas can't be pointed into), and on a
touch-only device a "needs a mouse" notice that holds the wasm back
(`Module.instantiateWasm`) unless the reader goes on anyway.
`demo/assemble_site.py BUILD_DIR SITE_DIR` assembles it (Surfer's web build
is fetched as `designs.toml`'s `[surfer]` pins it, never stored here),
`demo/check_site.py SITE_DIR` (Playwright with the installed Chrome) fails
unless every design loads with its expected top, its start trace answered
with some nets (read through `Module.najaOnMessage`, set by an init script), its tour stepped through and no console error (and a
phone gets the notice) -- add a design to both `demo.js` and
its `EXPECTED_TOPS`. A design is a gzip-compressed netlist kept in
`demo/designs/` (naja reads it as it is; tinyRocket, with the sky130
Liberty; its copyright and license in `REUSE.toml`), or RTL as upstream
wrote it, **never stored in this repository**: `demo/designs.toml` pins
its repository, commit and every file with its SHA-256, grouped by
copyright and license, and `assemble_site.py` fetches them into the site
(`--cache DIR`, by hash; `pages.yml` caches it on the manifest), failing
on any mismatch. It's loaded through a slang file list of ours naming
its files at their place in the viewer's file system (Ibex:
`demo/designs/ibex/ibex.f`, `/demo/ibex/...`; `demo.js` fetches every
file its `files` lists) or with its sources named in `demo.js` itself
(Microwatt's VHDL, top `core`). `assemble_site.py` writes the site's
`designs/NOTICE.txt` from `REUSE.toml` and `designs.toml` (and copies
the license texts it names from `LICENSES/`, or fetches those
`designs.toml` pins, which nothing kept here uses): never hand-write
that notice.

Otherwise the WASM app doesn't link naja — it talks to a netlist server over a
WebSocket instead. Start the server first, optionally with `--verilog <path>`
(a single Verilog netlist) and `--liberty <path> [<path>...]` (one flag,
listing the Liberty files defining its cell library — see
`build_arg_parser()`/`add_design_arguments()` in `python/naja_schematic/server.py`;
`scripts/najaeda_server.py` is just a wrapper that runs that CLI from the
source tree without installing the package):

```bash
python3 scripts/najaeda_server.py   # serves ws://localhost:8081/ws

# gate-level Verilog + Liberty example:
python3 scripts/najaeda_server.py --verilog design.v --liberty cells.lib

# SystemVerilog (elaborated with slang) example:
python3 scripts/najaeda_server.py --systemverilog a.sv b.sv --top top -D SYNTHESIS

# SystemVerilog from a slang command file (sources, +incdir+, +define+, ...):
python3 scripts/najaeda_server.py --flist design.f --top top
```

A design is required, exactly one of: `--verilog`; SystemVerilog via
`--systemverilog`/`--sv <path>...` and/or `--flist`/`-f <file>` (the two SV
inputs can be combined; `--flist` is the raw loader's `flist`); or
VHDL via `--vhdl <path>...` (`NLDB.loadVHDL()`, files in any order).
`load_design()` uses najaeda's raw `naja` API only, like `protocol.py`
(`NLDB.loadGateLevelVerilog()`/`loadSystemVerilog()`/`loadVHDL()`/
`loadLibertyPrimitives()`); `--top` reaches slang as
`frontend_options={"slang": ["--top", name]}`.
Each loader gets `progress=LoadProgress(...)` (`server.py`): a log line
on stderr as each of naja's stages starts, and how far it is every 2 s
within a long one, so a large design doesn't look stuck.
`--py-primitives <file.py|module>` (repeatable; `load_python_primitives()`)
calls the module's `load(db)` on the top NLDB before the design is loaded,
after `--xilinx` (najaeda's own `primitives.xilinx`) and before Liberty:
primitives built in Python, like kepler-formal's `py_tech_files`. Allowed with every design kind.
`--liberty` is loaded before any design kind, so SystemVerilog and VHDL
instances of its cells bind to them (as natively).
`--top` applies to SystemVerilog and VHDL, `--define`/`-D` only to
SystemVerilog, `--generic` only to VHDL (`loadVHDL(generics=)`), and
`--yosys-src` only to `--verilog`.
`--allow-unknown-designs` (or `--allow_unknown_designs`) maps to the
loaders' `blackbox_unknown_modules`, `blackbox_unknown_components` for VHDL
(see "Unknown cells" under Wire protocol).

The native CLI above takes these design flags too, so one command line
works with both, except `--xilinx`/`--py-primitives` (Python) and the
server's own (`--host`, `--port`, `--stdio`, `--review`, ...). It also takes
plain paths, which the server doesn't. `--version` prints the same line in
both (and in `naja-schematic render`): naja-schematic's version, naja's and
its commit.

(`scripts/test_server.py` is a minimal canned-response stub for protocol
testing without a real netlist backend.)

### Python package (`python/`, PyPI `naja-schematic`)

`python/naja_schematic` packages the Python side of the protocol with the
WASM viewer, so najaeda users get a viewer from `pip install` alone:

- `protocol.py` — the Python protocol implementation: `handle_request(dict)
  -> [dict]`, transport-agnostic, answering from the live `NLUniverse`. This
  is the file to keep in step with `LocalSNLProvider.cpp`.
- `session.py` — `ViewerSession`, one viewer's state above the protocol,
  shared by every transport below: it answers a message
  (`answer(json) -> [json]`), keeps the host's pushes (`annotate()`,
  `show_instance()`) and re-sends them after every `root_response` (the
  viewer clears diagnoses and selection on each root load), and records
  `instance_selected` notifications (`on_select(cb(id_path, path))`). Add
  host-facing behavior here, not in one transport. Universe access is split
  by who starts it: the viewer's requests go through the session's
  `run(fn)` hook (default: a private `RLock`), the host's own calls touch
  the universe directly on the host's thread -- so a host holding its lock,
  or running on the thread `run` hops to, never deadlocks on itself.
- `server.py` — the `naja-schematic` CLI (same flags as above, plus `--host`,
  `--open`, `--diagnosis <json>`, `--stdio`, `--source-root <dir>`
  (repeatable; `source_roots=` on `ViewerSession`/`ViewerServer`/`show()`),
  `--source-map FROM=TO` (repeatable; `source_maps=` there too),
  `--style <json>` (`style=`, pushed after every `root_response`),
  `--timing <json>` with `--timing-path N` (`timing=`, the same way),
  `--yosys-src` (with `--verilog`: `loadGateLevelVerilog(yosys_source_attributes=)`))
  and its two transports: a
  WebSocket server that also serves the viewer page on the same port
  (`static/index.html` sets `Module.najaWsUrl` from `location`, query
  string included), and JSON
  lines on stdin/stdout for a host that relays messages itself. In `--stdio`
  mode fd 1 is pointed at stderr (naja's C++ logger writes to stdout) and
  protocol output goes to a private dup of the original stdout. With
  `--diagnosis`, a `diagnosis_response` is pushed after every
  `root_response`.
  Also `ViewerServer`, the same page + WebSocket as an object for a host
  application that already holds the design (nothing is loaded):
  `start()`/`stop()`/context manager, on a background thread with its own
  event loop; `port=0` (the default) binds a free port, final once
  `start()` returns (`.port`, `.url`). Viewer requests are answered one at
  a time on a single worker thread, through `lock=` (held around each,
  exposed as `.lock`; a private `RLock` by default) or `run=` (e.g. hop to
  the host's thread). `stop()` abandons a request stuck in the host rather
  than waiting for it. The WebSocket requires a random `token` (in `.url`'s
  query, forwarded by `index.html`) and rejects browser `Origin`s other
  than its own page and `allowed_origins`, so other web pages can't read
  the design; `token=None` turns the token off. Pushes go to every
  connected viewer (`websockets` `broadcast`); selection callbacks get
  `(id_path, path)` in order on a callbacks thread with no lock held.
  `export_svg(path=None, callback=None, timeout=30.0)` returns the SVG
  (blocking; `TimeoutError` past `timeout`), or with `callback` returns at
  once; waiting refuses to run on the callbacks thread, and must not hold
  `lock` (the answer is a viewer request). The
  host swaps or edits the design inside `with server.replacing_design():`
  (or calls `design_changed()` itself, in the same critical section):
  every viewer reloads, and requests made for the old design are dropped
  (see `design_changed` under Wire protocol).
- `render.py` — SVG export with no browser or display:
  `export_svg(targets=None, path=None, *, nets=, instances=, traces=)`
  and `export_svgs([{...}, ...])` (one renderer process, each drawing on
  a clean view; all jobs resolved before anything is drawn, files written
  once all are drawn), on the design in the current `NLUniverse`, read on
  the calling thread. Drives `naja-schematic-render` (`bin/` in the
  platform wheels, or `$NAJA_SCHEMATIC_RENDER`; see "Headless renderer"
  above) as a viewer, answering through a `ViewerSession`, so the SVG is
  what a viewer showing the same things exports. Targets are resolved
  first (`session.instance_paths()`/`net_pin()`, `ValueError` on a bad
  one) into pushes (`drawing_pushes()`): `design_changed` (a clean view),
  the instances (`focus_instance`, then with `"add": true`), the nets and
  traces (`show_net`, traces with `"trace": true`), `export_svg`. In
  `targets` a tuple is one pin and a list holds several targets, so an
  instance path there is a list inside the list. Also the `naja-schematic
  render` subcommand (`render.main()`, dispatched from `server.main()`):
  the design flags plus repeatable `--instance PATH`, `--net INST:TERM[BIT]`,
  `--trace INST:TERM[BIT]` (or JSON, as the native `--focus`/`--trace`),
  `--svg FILE`; exits non-zero, writing nothing, on any unresolved
  target. Text paths are matched against the design (`/` ends a name
  only where such an instance exists, `_instances_matching()`), never
  split blindly, and ambiguity is an error. Tests:
  `tests/test_render.py` (drawing tests skip without a renderer unless
  `NAJA_SCHEMATIC_REQUIRE_RENDER=1`, as in CI).
- `widget.py` — `naja_schematic.show()`: an anywidget for Jupyter/Colab/
  VSCode notebooks. Its ES module is the bundle + `static/widget.js`; the
  viewer's requests come back over the widget comm channel as
  `{"json": "<message>"}` and are answered in the kernel (through a
  `ViewerSession`), so the view shows
  the netlist as edited by earlier cells. `Schematic.annotate(items)`
  pushes diagnoses; `show_instance()`/`selected`/`on_select()` exchange
  instances with najaeda (see "Getting to one hierarchical instance"
  under Wire protocol); `show_net()` draws a net as a colored trace (see
  `show_net` under Wire protocol). `ViewerSession`, `ViewerServer` and
  `Schematic` all have `show_net()` (`trace=True`: the pin's fan-in cone).

Wheels: the `build` job makes the sdist and a pure `py3-none-any` wheel
(no renderer: everything but `export_svg()`), the `platform-wheels` job
one wheel per platform with `bin/naja-schematic-render`, each on its own
runner in parallel: manylinux_2_28 x86_64 and aarch64 (in the manylinux
containers, `ubuntu-24.04-arm` for aarch64; libstdc++ linked statically),
macOS universal2, and Windows x64 (`win_amd64`, MSVC with the static CRT,
`naja-schematic-render.exe`; "Open in Editor" is compiled out there, its
shell quoting being POSIX). Tagged `py3-none-<platform>` by
`python/hatch_build.py` from `$NAJA_SCHEMATIC_WHEEL_PLATFORM` (the
executable is gitignored, like the bundle, and only included when present).
`test` runs on one runner per platform wheel (ubuntu, ubuntu arm, macOS,
Windows) and installs the wheel pip picks there from the built ones; its
`renderer_path()` check fails if that's the pure wheel.
The workflow keeps najaeda's public download count honest: it runs only
when the package's inputs change (`paths:`; tags always run), cancels a
pull request's superseded runs, tests the oldest supported najaeda on one
runner only, and the `test` and `colab` jobs keep pip's cache, keyed on
the latest najaeda release (read from PyPI's JSON API, not a download).
Don't add an uncached `pip install` of najaeda to CI.

The viewer bundle `static/naja-schematic.js` is **not** checked in: it's the
WASM target configured with `-DNAJA_SCHEMATIC_WASM_MODULE=ON` (single file,
wasm inlined, `createNajaSchematic({canvas, ...})` factory, one instance per
canvas), built by `.github/workflows/python-package.yml`, which also tests
the wheel and publishes it to PyPI on a `v<version>` tag (version in
`naja_schematic/__init__.py`, the project's single version: `CMakeLists.txt`
also reads it into `NAJA_SCHEMATIC_VERSION_STRING` for the C++ app's About
dialog, so a release is one edit plus a tag). For local work set
`NAJA_SCHEMATIC_BUNDLE` to a locally built bundle (see `_bundle.py`). Tests:
`pytest python/tests`. `python/notebooks/getting_started.ipynb` is the
Open-in-Colab notebook (badge in the top `README.md`): a walkthrough of the
widget against the released PyPI package. `python/notebooks/tinyrocket.ipynb` (a
gate-level RISC-V core with Liberty) is its sequel, kept apart because
najaeda holds one design at a time: in one notebook, *Run all* would leave
every view showing the last design. `tests/test_notebook.py` runs both
in a real kernel (nbclient) and, in the walkthrough, splices in a cell that plays the viewer
against its `view`, so a `Schematic`/protocol change that breaks it fails
CI; its install cell skips `pip install` when `naja_schematic` is already
importable, so CI tests the fresh wheel, not PyPI's. The workflow's
`colab` job runs the same test the other way (`NAJA_SCHEMATIC_COLAB_CHECK`):
the branch's notebook installing from PyPI as Colab does -- the current
release on PRs/main/weekly, the just-published one after a tag -- so a
notebook edit needing an unreleased API, or a release that breaks it, fails CI.

## Architecture

### Dual-mode, shared core

The app has two entry points that share almost everything except how netlist
data is sourced:

- **`src/main_native.cpp`** — native desktop: SDL2 + OpenGL 3.3 core, a plain
  `while` loop calling `appFrame()`. Backed by `LocalSNLProvider`, which loads
  netlists directly through the naja SNL C++ API in-process (Verilog,
  SystemVerilog, or pre-built SNL directories).
- **`src/main_wasm.cpp`** — browser/VSCode webview/notebook: SDL2 + OpenGL
  ES via Emscripten's `emscripten_set_main_loop()`. Backed by
  `JsBridgeProvider` when the host page sets `Module.najaSend` (embedded
  mode: the host owns the transport, requests go out through
  `Module.najaSend(json)` and replies come back through the embind-exported
  `Module.deliverMessage(json)` — what the notebook widget uses), otherwise
  by `WebSocketProvider`, a thin wrapper around `WebSocketClient` that
  connects to `Module.najaWsUrl` or `ws://localhost:8081/ws` (served by the
  `naja_schematic` Python package, see above). `main()` maps SDL's
  hard-coded `"#canvas"` selector to the instance's own `Module.canvas`
  (`specialHTMLTargets`), so several viewers can share a page, and with
  `Module.najaEmbedded` limits keyboard capture to the focused canvas.

Both providers implement **`INetlistProvider`** (`src/INetlistProvider.h`):
`send()`, `on_open()`/`on_message()`/`on_close()`/`on_error()` callback
registration, and `start()`. `LocalSNLProvider::start()` fires `on_open`
synchronously and answers requests in-process, as does `JsBridgeProvider`'s
(the host channel is already up); `WebSocketProvider` is a passive
wrapper since the underlying socket connects in its constructor.

`src/AppLogic.h` + `AppMessages.cpp`/`AppLogic.cpp` hold the logic shared
by the entry points. `AppMessages.cpp` has no SDL/GL (the headless
renderer links it without them; `AppLogic.h` only forward-declares
`SDL_Window`), `AppLogic.cpp` the windowed frame loop:
- `setupProvider(AppState&)` (`AppMessages.cpp`) wires all provider
  callbacks and calls `provider->start()`. All response-message dispatch (`root_response`,
  `instances_response`/`primitives_response`/`children_loaded`,
  `terms_response`, `nets_response`, `equipotential_response`,
  `expanded_instance_terms`, `error`, ...) lives here, driven by the
  `"response"` field of incoming JSON —
  this is the one place to look when tracing how a server/provider reply turns
  into UI state.
- `appFrame(AppState&)` runs one ImGui frame (poll events, build UI, render)
  and returns `false` on quit.

### Wire protocol

**Instance paths are lists: of ids, and of names.** Everywhere a
hierarchical instance is named, it's a list, root excluded (`[]` = top),
never a `"u1/u2"` string: escaped Verilog names (`\a/b `) can contain
`/`, so splitting on it corrupts the path. A bare string passed to the
Python API is one name, never split. Don't add `/`-parsing conveniences.

A path comes in two parallel forms:
- **`id_path`** — naja instance ids (`SNLInstance::getID()`, unique among
  the instances of the parent design; najaeda's `Instance.pathIDs`), e.g.
  `[3, 7]`. This is the identity, and the preferred form: it's the only
  one that reaches **anonymous instances**, which all have the name `""`
  (so two anonymous siblings are indistinguishable by name). Netlist
  instances are never renamed to make names unique.
- **`path`** — instance names, e.g. `["u1", "u2"]` (`""` for an anonymous
  level). Kept for display and for backward compatibility: every message
  that accepted a name path still does.

Requests that name an instance (`resolve_instance`, `get_properties`,
`instance_selected`), the `focus_instance` push and diagnosis items
carry `id_path` and/or `path`; when `id_path` is present it wins. A name
path never resolves through `""` (anonymous instances need `id_path`).
Both backends resolve with the same rule (`resolveRequestPath()` in
`LocalSNLProvider.cpp`, `resolve_request_path()` in `protocol.py`), and
both send an anonymous instance's name as `""` (not naja's `getString()`
placeholder). The shared cases in `tests/data/anonymous_protocol_cases.json`
are run against both (`python/tests/test_anonymous_instances.py`,
`tests/provider/LocalSNLProviderProtocolTest.cpp`) -- add a case there
when changing how either resolves or answers.

**Unnamed terms and nets** get the same treatment. The gates naja builds
for SystemVerilog operators (`and_N`, `or_N`, `not_1`, ...) have unnamed
terms (output id 0, input bus id 1), and elaboration leaves many nets
unnamed. Both backends send their name as `""` (never a made-up one), and
the viewer shows `<pin #id>` (`displayTermName()`, `displayPinLabel()`
for a label already ending in `[bit]`) and `<net #id>` (`displayNetName()`)
-- distinct from an instance's `<#id>`. Display only, never parsed: terms
and nets are addressed by id. A gate symbol's bus pin draws only its range
(`[1:0]`); the full name is in its tooltip.

So everything that names a pin or net takes its id, preferred over the
name, as everything naming an instance takes `id_path`: `term_id`/`net_id`
in `get_properties`/`get_sources`/`load_source` (`requestTermOrNet()`/
`request_term_or_net()`; the viewer sends both, the name for older
hosts), `term_id` (+ optional `bit`) on `net` diagnosis items
(`DiagnosisStore::findTermItems()`, matched by id only), `"term_id"` in
the native `--trace`/`--equipotential` JSON and a page's `trace`
(`termRequest()`), and `render`'s `--net`/`--trace` (`"term_id"` in the
JSON, `INST:#ID` in the text). Never a made-up name. Shared cases:
`tests/data/unnamed_term_protocol_cases.json` (a built netlist; a term
or net named `""` there is created unnamed, and a pin's term may be
given by id).

**Unknown cells.** With unknown designs allowed (off by default in both
hosts), naja loads an instance of a module nothing defines as an *auto
black box*: its pins exist, their directions are `Undefined` (except one
tied to a constant, which naja sets to Input). Both backends then infer a
direction per cell term from the netlist -- `DirectionInference`
(`src/DirectionInference.h`, which states the rules) and
`infer_unknown_directions()` in `protocol.py`, computed the first time
such a pin is sent and dropped on every `load_root` -- never from a name.
In VHDL it's an instance of a declared component nothing defines, whose pins
keep the directions the component declares (nothing to infer).
On the wire, `"direction"` is always the *effective* side, so layout and
older viewers need nothing new: naja's own, else the inferred one with a
sparse `"direction_status": "inferred"`, else Inout (right side) with
`"unknown"` (`wireDirection()`/`wire_direction()`; a bus term: its bits'
when they agree). A trace's partial net drops readers by that effective
direction too. Instance entries (a tree level's `models`, equipotential occurrences,
`instance_resolved`'s `instance`) carry a sparse `"blackbox"`: `"unknown"`
for an auto black box, `"user"` for a module the design declares with no
contents (`withBlackbox()`/`with_blackbox()`, through naja's
`isAutoBlackBox()`/`isUserBlackBox()`, bound in najaeda 0.8.4).
Properties' Type says "Unknown cell"/"Black box", a pin's Direction e.g.
"Output (inferred)" or "Unknown". The viewer hatches an unknown cell's box
(`drawUnknownHatch()`, `SchematicPalette::unknownHatch`), puts a `?` after
an unknown-direction pin's name, and says so in the box, pin and tree
tooltips (`DirectionStatus`, `BlackBoxKind` in `Types.h`). Shared cases:
`tests/data/unknown_cell_protocol_cases.json` (on
`tests/data/unknown_cells/design.v`).

The C++ viewer follows the same rule internally: an instance's identity is
an `InstancePath` (`std::vector<InstanceRef>`, `Types.h`), each segment an
`{id, name}` pair that compares **by id only**, used directly as map/set
key; composite keys are `std::tuple`s, never strings joined with `/`, `|`
or any other separator. `writePath()`/`readPath()` put it on the wire as
the `path` + `id_path` pair (`instance_path` + `instance_id_path` for the
echoed tags). Joined strings exist only for display (`displayPath()`,
`properties_response`'s `subject`), where an anonymous level shows as
`<#id>` (`displayName()`, `display_name()` in `protocol.py`), and are
never parsed back.

Requests/responses are JSON with a `"request"`/`"response"` type field (e.g.
`load_root`, `load_instance`, `load_primitives`, `load_terms`, `load_nets`,
`load_equipotential` → `*_response`). Both `LocalSNLProvider` (native,
`buildRootResponse()`/`buildInstancesResponse()`/etc.) and
`python/naja_schematic/protocol.py` (WASM/browser/notebook) must independently implement this same
protocol — when changing one side, check the other.

A tree level (`instances_response`/`primitives_response`) sends the fields
that depend only on a child's model once per model, in a `"models"` table
in order of first use (`model_name`, `primitive_type`, `design_ref`,
`has_terms`, `has_primitives`, `has_instances`, `has_nets`, `blackbox`),
and per child only `name`, `child_id`, `has_sources` and `"model"`, its
index in the table: a gate-level module has a hundred thousand instances
of a few dozen cells, and repeating those fields made most of the reply
(and of the viewer's parse, `BM_ReceiveTreeLevel`). `instance_entries()`
in `protocol.py`, `buildInstancesResponse()`; the viewer merges them back
in `from_json(InstancesResponseJson)` (`Types.cpp`), dropping a child
whose index names no entry. The root's entry keeps its fields inline.

`root_response` also carries `"server"`, what answers the viewer:
`{"name", "version", "naja", "naja_git"}` -- `server_info()` in
`protocol.py` (this package's `__version__`, `naja.getVersion()`,
`najaeda.git_hash()`; also logged at server start), and in
`LocalSNLProvider::buildRootResponse()` the app itself
(`NAJA_SCHEMATIC_VERSION_STRING`, `naja::NAJA_VERSION`/`NAJA_GIT_HASH` from
the linked naja). Help > About shows it under "Server" (`AppState::serverInfo`);
the viewer's own section has only its version and commit, since a browser
viewer contains no naja.

`load_nets`/`nets_response` mirrors `load_terms`/`terms_response` exactly
(same `gui_id`/`design_ref` request shape, same bus-vs-scalar `msb`/`lsb`
response shape, lazily populating a `NetlistTreeGroupNode::Type::Nets` group
next to `Terms` under an instance node) with one deliberate asymmetry: a net
entry carries no `child_id` and offers no "Show Equipotential" action — a
net has no direction, and get_properties identifies it by name (`"net"`
field) rather than by the provider-specific numeric id a term's
`load_equipotential` request needs. It does carry its `net_id`
(`SNLNet::getID()`), only to anchor review threads (`getNetID()`; absent
from older hosts), and a sparse `"port": true` when every bit of it is on
a term of its design (`isPortNet()`/`is_port_net()`; a bus with only some
bits on ports isn't one): the selection panel lists such a net as its
port, not again among the internal nets (older hosts: every net is
listed). See `NetlistTreeNetNode`/
`NetlistTreeBusNetBitNode` in `NetlistTree.h/.cpp`.

Both `nets_response` and the `has_nets` flag filter out anonymous scalar
constant nets (unnamed 1'b0/1'b1 tie-offs, e.g. naja's implicit tie-off of
an unconnected input) — structural noise, not user-authored signals — via
`isAnonymousConstantNet()`/`hasVisibleNets()` (`LocalSNLProvider.cpp`) and
`is_anonymous_constant_net()`/`has_nets()` (`protocol.py`), the same
spirit as `hasVisiblePrimitiveInstances()` filtering `isAssign()`
primitives. A *named* or *bus* constant is still shown — the filter is
deliberately narrow (unnamed **and** scalar **and** constant 0/1) so it
only hides the implicit tie-offs, not anything a designer wrote by hand.

`search_instances`/`search_response` finds instances anywhere below the top
(View > Find Instance..., Ctrl/Cmd+F), since the tree holds only the levels
opened so far:
```json
{ "request": "search_instances", "search_id": 7, "pattern": "state*",
  "match": "name",             // or "model": the module/cell instantiated
  "case_sensitive": false, "primitives": true, "limit": 1000 }   // the defaults
{ "response": "search_response", "search_id": 7,   // echoed
  "total": 45210,              // all matches, exact; results: the first `limit`
  "results": [ {"path": ["u1", "state"], "id_path": [1, 4], "model_name": "DFF"} ] }
```
The pattern is the panel filter's (`NamePattern.h`, `name_pattern()`): a
substring, or with `*`/`?` a glob over the whole name; never split on `/`.
Names equal to it come first, then tree order; assigns are left out, an
empty pattern finds nothing. Each *design* is scanned once per search
(`InstanceSearch` in `LocalSNLProvider.cpp`, `_handle_search_instances()`),
keeping how many matches it holds and has below, so the total costs no walk
of the occurrences and the walk listing them only goes where there are
some: 400k distinct instances (2M occurrences) take about 0.1 s natively,
0.2 to 0.6 s in Python. No index is kept, since a notebook edits the
netlist between searches. Shared cases: `tests/data/search_protocol_cases.json`.

`trace_driver`/`trace_driver_response` is "Show Equipotential" extended to the
whole combinational fan-in cone: same `path`/`term_id`/optional `bit` request
shape as `load_equipotential` (plus an optional `bits` list to trace several
bits of one bus term in a single request). The reply holds every net in
the cone. For grouped net displays, `fan_in: false` keeps the start nets
and includes all of their receivers:

```json
{ "response": "trace_driver_response",
  "equipotentials": [ {"terms": [...], "occurrences": [...]}, ... ],  // each = an equipotential_response body
  "truncated": false }
```
Starting from the requested net, each output pin on it is a driver; if its
cell has a combinational timing model (`SNLDesignModeling`) the cone crosses
it and continues with the net on every input pin that arc depends on. It stops
at sequential cells (flop/latch outputs), cells with no timing model
(blackboxes) and top-level input terms -- those are the "drivers" the cone
ends at. Each net lists its drivers plus only the receiver pins the trace
entered it through (the start pin, or the input pin of the cell being crossed;
several if the net is reached more than once) -- *not* every reader on the net,
unlike `equipotential_response`. Nets are returned breadth-first from the
requested one and de-duplicated, capped at `kMaxTraceNets` (`MAX_TRACE_NETS` in
`protocol.py`, 500) with `truncated: true` when hit. The reply also echoes
the pin traced from, `"start": {"path", "term_id", "bit"}`, as
`equipotential_response` does: a trace lists leaf pins only, so a box's
pin can be absent, and the viewer adds it to its net
(`EquipotentialView::addStartPin()`) so the cone reaches the box. A multi-bit
response carries `start_bits` on each net, identifying the start pins on
that net. `AppMessages.cpp` adds
each to `GUIData` in order; the layered placement breaks ordering ties by
first appearance, so the cone keeps a stable shape as it grows. Reachable from the tree
(right-click a term/bus-bit row -> "Trace to Driver (replace view)", which
clears the view first, or "Trace to Driver (add to view)", which overlays the
trace) and from the schematic (right-click a pin -> "Trace to Driver (add to
view)"; the schematic never clears). The tree's "Show Equipotential" comes
in the same two variants (`clearView` on
`NetlistTree::sendLoadEquipotential()`/`sendTraceDriver()`). Both work one
bit at a time: a bus row offers neither for now (only its bit rows do). A
whole-bus trace (the `bits` list) is still supported by both providers but
has no menu entry.

Traces overlay: the viewer sends an optional `trace_id` (an int) with every
`trace_driver` request, and both providers echo it back unchanged in the
`trace_driver_response`. Each net the reply carries is tagged with it
(`Equipotential::traceIds`; `direct` marks a net also shown on its own), and
a net the view already shows is not added twice but gets the new trace
recorded on it (`GUIData::addEquipotential(eq, traceId)`). The schematic draws
each visible trace in its own `TraceStore` color. A wire tree two visible
traces go through is striped in their colors (`NetRoute::stripeColors`,
dashes anchored to world coordinates; plain convergence color when zoomed
too far out to read them), and a gate they share is outlined in the
near-black convergence color (unless the gate is styled or
`convergence_outline` is off) -- only a gate each trace's own reply listed
on the net (`Equipotential::traceInstances`): a trace's partial net folded
into a fuller one already shown doesn't reach that net's other readers. A
diagnosis color
always wins over a trace color. A hidden trace keeps its nets in the layout,
drawn faint, so nothing moves. `GUIData::removeTrace()` drops only the nets
nothing else still shows. A reply with no `trace_id` (an older server) still
becomes a trace of its own.

The tree's "Show Equipotential" is a **one-net trace**: `load_equipotential`
takes the same optional `trace_id` (registered under the pin's label plus
" (net)"), both providers echo it in the `equipotential_response` (even an
empty one), and the net gets a color, a Traces tab row and stripes where it
meets other traces. A schematic pin click sends no `trace_id`: those nets
are exploration and stay the plain wire color (a `direct` net). An empty
reply to a tagged request drops its trace, so no empty row is left.

`equipotential_response` also echoes the pin it was asked about,
`"start": {"path", "term_id", "bit"}`, and `"found"`: whether that pin
resolved. A found pin with nothing else on its net -- no net at all (an
empty reply), or a net holding only itself -- is **not connected**:
`EquipotentialView::noteUnconnectedReply()` marks it (`markUnconnected()`,
`Port::unconnected`), and it's drawn with a no-connect cross (on a
top-level port, past its flag's tip), says "Not connected" in its tooltip,
and is never requested again; the console logs it. A pin that didn't
resolve (`found: false`) is never marked. Shared cases in
`tests/data/anonymous_protocol_cases.json` cover both kinds.

Pin lists say so up front, so a pin needn't be clicked to get its cross:
the terms of `expanded_instance_terms` and `instance_resolved` and the
`ports` of `top_view_response` carry a sparse `"unconnected": true` on a
pin alone on its net outside the instance (or with no net) and inside it
(a primitive has none) -- `isUnconnectedPin()` in `LocalSNLProvider.cpp`,
`is_unconnected_pin()` in `protocol.py`. Conservative and local: a net
going on through a port of the parent counts as connected, so a flagged
pin is always one a click would mark too (the converse needn't hold).
The viewer marks them as the list arrives (`ExpandedPort::unconnected`,
`markUnconnectedPorts()`); a merged bus pin or flag is crossed when every
bit is. Shared cases in `tests/data/top_view_protocol_cases.json`.

Extending the schematic by hand works pin by pin. A box drawn with a dashed
border shows only the pins on nets already in view; double-clicking its body
sends `expand_instance_terms` and reveals the rest. Pins whose net isn't in
the view yet are "open" (`Port::open`, drawn with a hollow-circle stub), and a
**single click** on one sends `load_equipotential` for its net (the stub fills
while it loads; `SchematicInteraction::PendingRequests` stops repeat sends).
A single click on a merged bus pin sends one `load_equipotential` per open
bit (`g_busOpenBitsByPortId`, `requestBusNets()`) and the pin stays merged,
so bits joined to another merged bus pin are one bus wire; a double-click
toggles the bus (`toggleBus()`): a merged pin splits into its bits, a bit
merges them back. A top-level bus is one flag the same way, wired bits
included (`PortStub::members`, their wires reach the flag through
`logicalToRenderedPortId`) -- but only while its wired bits all lead to
the same pins: bits going apart would be one wire tree from the flag,
drawn as if their nets were joined, so such a bus gets a flag per group of
bits that stay together (`d[31:2]`, `d[1:0]`), bracketed (a double-click
splits a group into bits, it can't merge the groups). A bus crossing a
module's frame follows the same rule: one frame pin per group of bits that
come from one pin and lead to the same ones on both sides of the edge.
`groupBusBits()` finds the groups of both at once, splitting whole buses
until nothing changes. An expanded bus's bits stay tied together by
a bracket: on a box, inside it before their names (`Port::busBracket`,
`drawBusBrackets()`; the box is a grid step wider); on the sheet's edge,
its bit flags are stacked as one block (`stackPorts()`' `blocks`, ordered
by what they lead to) with a bracket on their outer side and the bus's
name past it, turned along it (`SchematicView::PortBracket`, `drawPortBrackets()`).
Hovering a pin
highlights it and shows a tooltip naming its click action. When the requested
net arrives the view pans so the clicked *pin* stays put on screen -- under
the cursor that clicked it -- even though the whole schematic is laid out
again, and nothing else moves the view: what the net adds off the canvas
stays there (panning to it used to move the pin away from the cursor).
And it changes as little as possible: the layout before the click's net
arrived becomes the placement's hints (`g_layoutHints`, see "Stability"
under `SchematicLayout`), so the boxes already shown keep their columns,
order and heights, and a net against their columns is drawn as a feedback
wire rather than moving them; only a pin click does this -- any other
change (expanding a box, a tree action, a host push, a headless export)
lays out fresh. The new layout is drawn at once, never animated: sliding
boxes and fading wires in made every wire blink on each click, for little
gain once the hints keep boxes in place. Resizing the canvas fits the
drawing again unless the user moved the view since the last fit
(`SchematicView::updateFitIfNeeded()`; code that moves the view on the
user's behalf calls `holdView()`). Pins are hit-tested nearest-first by
`SchematicInteraction::pickPin`. `GUIData::addEquipotential()` rejects a net
whose endpoints are all already shown (`equipotentialCovers()`), so neither a
re-click nor a trace re-listing a shown net draws its wires twice.

Every pin of an equipotential (`terms` and `occurrences` entries) also
carries the net it's on at its own level -- the instance's parent design,
or the top for a port -- as `"net"` (`"name[bit]"` for a bus-net bit,
`""`/`"[bit]"` when unnamed), `"net_id"` (a bus bit's: its bus's id) and,
on a bus-net bit, `"net_bit"`, all absent when unconnected: `setNet()` in
`LocalSNLProvider.cpp`, `net_fields()` in `protocol.py`
(`BitTerm::net`/`netId`/`netBit`). A wire tree is
named by its driver's net (`Item::netName`, `displayNetLabel()` for an
unnamed one): the SVG's `data-net`, and the bus label. A tree carrying
several bits is named by all of them (`busWireName()`, from each bit's
net id and bit, `NetWire::bitNets`): `z[3:0]` for one bus net's bits,
else the nets' names listed. On screen a bus name goes by the wire's slash
where it covers no other name, box or wire and doesn't read as the next
wire's; with no such place it's left out (`drawRoute()`; `data-net` keeps
it). Older hosts send
no net: the driver pin's label is used. Each drawn wire tree also keeps
its net as `get_sources`/`get_properties` address one (`NetAddress`:
the design's instance path, `net_id`, `bit`; `NetRoute::net`) -- read
from the segment's graph node when the net is split at frame pins (the
net *in that frame*), else from the driver pin -- and right-clicking a
wire (after pins, before box bodies, as a click) selects it and offers
its Show Sources/Show Properties, never the enclosing frame's. A merged
bus wire's has no bit.

An equipotential body (`equipotential_response`, each `trace_driver_response`
net) also carries the net's **structure across the hierarchy**, `"graph"`,
from naja's equipotential graph (`SNLEquipotential` built with
`keepGraph`/`keep_graph=True`):

```json
"graph": {
  "nodes": [   // one per net segment: the net in one design, at one path
    {"path": [["u_mid", 1, "mid"]],          // instance levels, [] = top
     "net": "i", "net_id": 0, "bit": 3,      // bit: a bus-net bit only
     "occurrences": [2], "terms": []} ],     // indices into the body's lists
  "edges": [
    {"kind": "port", "from": 0, "to": 1,     // outer -> inner
     "pin": {"path": [..., ["u_mid", 1, "mid"]], "name": "i",
             "child_id": 0, "direction": 0}},  // + "bit"; path ends with the instance
    {"kind": "assign", "from": 1, "to": 2} ] }   // input -> output
```
A feed-through is explicit: a node with no pins and two port edges (ports
on one inner net), or two nodes of one instance joined by an assign edge.
Every branch holding none of the body's listed pins is pruned (a module
the net enters but reaches nothing in; in a trace's partial net, the way
to a reader it doesn't list); nodes and edges keep naja's discovery order,
the same from both backends. `graphJson()` in `LocalSNLProvider.cpp`,
`graph_json()` in `protocol.py`. Shared cases:
`tests/data/crossing_protocol_cases.json` (built netlist; a net's `term`
may list several terms there) and `crossing_assign_protocol_cases.json`
(Verilog: assigns, buses).

The viewer draws it as **frame pins** (with Show Hierarchy): a net with a
graph is wired one segment at a time, each segment's wire tree inside its
own frame, joined through pins on the frames' edges -- a marker where the
wire crosses the edge and the pin's name inside, above the wire
(`framePinLabelRect()`). The marker is the **hierarchical pin** glyph
(`drawHierPinMarker()`: an arrowhead pointing the way the signal flows, a
diamond for an inout, in `SchematicPalette::hierPinLine`/`hierPinFill`),
shared with an opened instance's pins (below). Green flags
(`portFill`/`portLine`) are only ever the top design's ports, so a pin of
a module never reads as a primary input or output. `SchematicLayout::splitNet()` cuts the net: from
the driver's segment, a pin is on a frame's left edge when the signal flows
in, its right edge when it flows out; nodes joined by an assign, or by a
pin of a module with no frame, are one segment. A pin has two faces at one
point (`Port::framePin`, `innerFace` for the inside one, which isn't
drawn), the inner face's wire leaving the other way. A module a net only
goes through, with no leaf of it drawn (a feed-through), gets an empty frame
(`EmptyFrame`), in a column of its own after the net's driver -- only on a
net that is split (every end on a graph node), or it would float unwired. Frames make
room for their pins (`FrameRoom`), which line up with what they lead to
inside, deepest frames first; their edges split the routing channels and
they keep other segments' spines out (`RouteRegion`, `RouteNet::confined`),
so a wire only enters a frame through one of its pins. A segment is named
by the net at its source (`data-net`). A net without a graph, or one
`splitNet()` can't map (a fanout summary on it), is drawn whole, crossing
frames as before.

**Same drawing from the top or from inside.** Opening instances from the
top sheet down and reaching the same nets from a cell inside a module must
end on the same drawing (the same shapes, pins, frame pins, labels and
wires; positions may differ by the layout hints of the steps taken).
`openInstances()` therefore gives every net it joins a graph
(`composeOpenedGraph()`): the shown nets' graphs merged, one node per
(design path, net id, bit); a shown net without one (a top sheet's: all its
pins at one level) as one node at that level; each opened instance's net a
node at the instance's path (several, chained by assign edges, when an
assign joins nets there; the pins' `net`/`net_id` say which), with a port
edge from the node one level up holding the instance's pin; its pins with
nothing outside (`BoundaryPin`) on its node. A frame reached from inside
(only what was explored drawn in it) has a "+" that opens it whole, as its
box would. `TopDownBottomUp` in `tests/EquipotentialViewTest.cpp` explores
one design both ways and compares the exports: extend it when either path
changes.

**Constant sources.** A net driven by a structural constant -- a net naja
types `Assign0`/`Supply0`, `Assign1`/`Supply1`, `AssignX` or `AssignZ`
(an `assign n = 1'b0`, a tie-off), reached through assigns
(`TraverseAssigns` crosses them and lists no assign pin), named aliases,
bus bits and ports -- has no pin driving it, so both hosts say so,
sparsely (absent on an ordinary net):
```json
"constant": "0",                     // naja's summary (isConst0/1/X/Z); absent if they disagree
"constant_sources": [                // one per constant net segment kept, discovery order
  {"value": "0", "path": [],         // "0" | "1" | "x" | "z"; the design it's in ([] = top)
   "net": "", "net_id": 0}]          // as pins name nets (+ "net_bit" on a bus-net bit)
```
on every equipotential body (`equipotential_response`, each
`trace_driver_response` net, top/instance view bodies), and `"constant"`
on the graph node of a constant net, which pruning never drops (it drives
the net, even with no pin on it). From naja's net type only
(`netConstant()`/`equipotentialConstant()` in `LocalSNLProvider.cpp`,
`net_constant()`/`equipotential_constant()` in `protocol.py`), never from
a name or a captured value (`SignalValueStore` never makes one). A pin a
constant drives is never `unconnected` (`aloneOnNet()`/`_alone_on_net()`),
and a reply with a constant is never marked so (`noteUnconnectedReply()`).
Shared cases: `tests/data/constant_protocol_cases.json` (on
`tests/data/constants/top.v`: 0/1/x/z, aliases, mixed bus bits, a
constant in a module, an undriven and an ordinary net). The viewer turns
each source into a made-up one-pin driver, `SchematicLayout::
addConstantSources()` (before `foldIntoBoxes()`, so one inside a closed box
becomes the box's pin): a path in the constant's design plus an id from
`kConstantIdBase`, on its graph node, `PrimitiveType::Constant`, pin
"1'b0".."1'bz". It's never sent to the host (`g_constantPinById`, not
`g_portEquiByPortId`; no selection, no menu) and drawn by
`drawConstantInstance()`: 0 and 1 as a tie cell's ground and supply
symbols (`drawTieInstance()`), X and Z as a tag holding the letter (SVG
`class="constant"`, `data-value`, `data-scope`; its net's
`data-constant`). An undriven net
has none. Older replies (no fields) draw as before.

An input bit connected directly to an unnamed scalar literal net carries
`"inline_constant": "0"` (or `"1"`, `"x"`, `"z"`) in occurrence,
interface and hierarchy-crossing pin entries. In an opened view's
`terms` entry it describes the connection outside the module. The viewer
draws a symbol on each such input and omits that branch from routing. A
named net driven by an assign still routes from its constant source,
even when Naja shares that source with inline inputs. A collapsed bus
shows a compact annotation with the tied bits listed in its tooltip:
on the pin's tick when every bit is tied (`Port::inlineConstantAll`),
reading the value (`0101`), else above the shared wire with a lead down
to it, reading the tied bits and their values (`[1:0]=01`). Past 8 tied
bits, a bus tied whole reads as a sized hex literal (`32'h0000_00ff`, up
to `kMaxHexConstantBits`, 64), else the count (`12 tied`): a partly tied
bus, a wider one, or a hex digit mixing x/z with 0/1.

Occurrence `path` entries (in `equipotential_response` and each
`trace_driver_response` net) are `[name, child_id, model_name]`; the third
element is optional on parse (`InstTermOccurrence::pathModels`, `""` when
absent). It lets the schematic keep the design hierarchy of whatever it
shows (**View > Show Hierarchy**, on by default, also in the canvas context
menu): `layoutHierarchyGroups()` in `EquipotentialView.cpp` draws every
module enclosing a displayed leaf as a nested translucent frame labelled
`instance (Model)`, re-laying the leaves out inside it — each leaf keeps the
logic level the layered placement gave it (inside a frame its leaves and
sub-frames are bucketed into columns by level) and, where the column allows,
the height that aligned its pins. Frames are
`InstanceShape`s with `isHierGroup` set, inserted at the front of
`SchematicView::instances` and drawn before the nets
(`SchematicView::render()`); the leaves stay top-level shapes, so wiring and
hit-testing are unchanged. Right-clicking a frame offers Show Properties and
"Zoom to Module". The bottom "Equipotential" tab lists every net of the
last trace (not just the last net), each as a tree of the modules it goes
through (`EquipotentialTree` under Core modules).

Instance entries (the `models` of `instances_response`/`primitives_response`,
equipotential occurrences, `instance_resolved`'s `instance`) carry a
`primitive_type` (`"and"`, `"nand"`, `"or"`, `"nor"`, `"xor"`, `"xnor"`,
`"inv"`, `"buf"`, `"dff"`, `"scan_dff"`, `"assign"`, `"tie0"`, `"tie1"`, `"mux"`,
`"add"`, `"sub"`, `"mul"`, `"shl"`, `"shr"`, `"ashr"`, `"divmod"`,
`"half_adder"`, `"full_adder"`, `"unknown"`) that picks the gate
symbol `SchematicView::drawInstance()` draws, and term entries carry
`"clock": true` on a sequential cell's clock pin (the DFF clock notch).
Both come from naja's modeling of the cell -- `SNLDesignModeling`'s
truth-table checks (`isAnd`, ..., `isConst0`/`isConst1` for tie cells, whose
Liberty `function` is `"0"`/`"1"`; `isMux`, at any width, since a bus mux
is one NLDB0 mux2), `isSequential` and `isClock`, and term roles (a
sequential cell with a `ScanInput` and a `ScanEnable` term is `"scan_dff"`:
`hasScanMux()`/`has_scan_mux()`) -- and
**never from a cell or pin name**: a cell naja has no model for (e.g.
gate-level Verilog without Liberty) is `"unknown"` and draws as a box. A
mux is a trapezoid (`SchematicLayout::muxSlant()`); a scan flop is a mux
feeding a flop in one symbol (`InstanceShape::scanMux`, laid out by
`symbolGeometry()`): only pins naja marks `data_input`/`scan_input` go on
the mux, `scan_enable` rises into its bottom, every other pin (one with no
role included) runs past it to the flop (`scanPinGroup()`); the word-level
operators SystemVerilog lowers to (`NLDB0::isAddSub()`/`isSubtract()`,
`isMultiply()`, `isShift()` + `getShiftSignature()`, `isDivMod()`) are
boxes with a circled operator glyph (`isOperatorSymbol()`,
`kOperatorGlyphW`). `protocol.py` uses najaeda's bindings of the same
checks (`SNLDesign.isAddSub()`, `isSubtract()`, `isMultiply()`,
`isShift()`, `isShiftRight()`, `isShiftArithmetic()`, `isDivMod()`).

A mux's inputs carry what they do in `"role"`: `"mux_select"`,
`"mux_data0"`/`"mux_data1"` (passed when the select is 0/1), from the
cell's function (`SNLDesignModeling::getMuxInputs()`, `muxPinRole()`/
`mux_pin_role()`) whatever the order of its pins, which Liberty cells
declare in any. The viewer puts data 0 above data 1, each keeping its row
when only the other is shown, and the select under the body, its lead rising
into it (`muxGeometry()`, `InstanceShape::scanMux`). A half or full adder
cell is recognized from both its functions together
(`SNLDesignModeling::getAdderCell()`) and drawn as an operator box ("HA",
"FA"); its complemented sum or carry carries `"inverted": true`, a bubble on
the box's edge (`drawOutputBubbles()`). Shared cases:
`tests/data/mux_adder_protocol_cases.json`.

Canonical word-level bitwise gates (`NLDB0::isWordBitwiseGate()` /
`getWordBitwiseGateType()`, the same methods on `SNLDesign` in Python) are
classified before the single-output truth-table checks. Their bus terminals
remain `Y`, `A0`, `A1`, ... even at width one. The viewer keeps each word
operator as one instance; it collapses bus pins as usual and draws a box
when several output pins are expanded. `tests/data/sv/operators.sv` covers
the classifications in both providers.

A gate with **inverted inputs** (a Liberty `!(!A*B)`) is sent as its base
gate, and each inverted input term carries a sparse `"inverted": true`:
naja's `SNLDesignModeling::getInvertedInputGate()` (AND/NAND/OR/NOR, two to
six inputs) and `isInvertedInput()`, asked before the strict `isAnd()`...
checks. naja keeps the form the Liberty function was written in (`!(!A*!B)`
stays a NAND with two bubbles, not the OR its truth table equals), else
takes the truth table's form with fewest bubbles. Never `getGatePolarity()`,
whose choice differs between naja versions. The viewer draws a bubble
between the pin's tick and the body (`Port::inverted`,
`drawInputLeads()` in `SchematicView.cpp`), the gate `kInputBubbleW`
wider (`symbolGeometry(..., inputBubbles)`). Shared cases:
`tests/data/gate_polarity_protocol_cases.json` (a Liberty file and a
gate-level netlist, loaded Liberty first).

`load_top_view`/`top_view_response` draws the **top design as a sheet**,
the way schematic tools present it: no box or frame for the top, its
ports as flags on the sheet's edges (`stackPorts()`), its contents inside.
Request: `{"request":"load_top_view","contents":true,"max_instances":250,
"auto":true}`. Reply: `found`, `name`, `ports` (every bit term, the
`expanded_instance_terms` shape), `instance_count` (the top's instances,
assigns excluded), `contents` (true only when asked and `instance_count <=
max_instances`; default `kMaxTopViewInstances`/`MAX_TOP_VIEW_INSTANCES`,
250) and `nets`: when `contents`, every top-level net as an
`equipotential_response` body -- top ports in `terms`, the pins of the
top's own instances (one level, hierarchical ones too, as boxes with the
hierarchy toggle) in `occurrences` -- so the whole equipotential pipeline
(placement, routing, fanout summaries, traces, styles) draws it unchanged.
Nets an assign joins are one body (assign pins left out); nets with
under two pins are skipped, unless a constant drives the body (it carries
`constant`/`constant_sources`, see "Constant sources", and is kept with a
single pin).
`buildTopViewResponse()`/`_handle_load_top_view()`, shared cases in
`tests/data/top_view_protocol_cases.json`. The cap exists because the
layout is rebuilt every frame and grows superlinearly (release build,
2-input gates, before routing was cached: ~8 ms/frame at 250, ~33 ms at
500, ~130 ms at 1000; with `RouteCache` and drawing only what's on the
canvas, about 2 ms at 250 and 7 ms at 1000 when nothing changes), and
because a page of thousands of gates reads as nothing: a large flat
netlist gets its ports, explored by clicking them (`showTopPorts()`, open
`Port`s on port flags with `PortStub::ei == kNoEqui`, replaced by the
flag of a net that reaches the port; a bus is one flag, `d[7:0]`
(its wired bits too, while they lead to the same pins), loaded by a click and split by a double-click like
a box's bus pin, key
`BusGroupKey{{}, base, isInput}` in `g_expandedBuses`) or tracing from them. Sent on every
first `root_response` with `"auto": true` when `AppState::showTopOnLoad`
(set by `main_native.cpp`/`main_wasm.cpp`, never by the headless
renderers, whose drawings hold only what they're asked for); an `auto`
reply only draws into an empty view, so a host's focus or nets pushed
meanwhile win, nets still on their way included (`ShowNetStore::pending()`;
if none of them draws anything, the sheet is asked for again,
`hostNetSettled()`). The tree's root offers Show Contents / Show Ports (replace
view). Older hosts don't answer it: nothing is drawn.

`load_instance_view`/`instance_view_response` **opens a hierarchical
instance**: the "+" on its box (or its menu's Open Instance) draws it as
its contents, laid out like any other nets, inside its frame, instead of
as a box. Request: `{"request":"load_instance_view","path":[...],
"id_path":[...],"max_instances":250}`. Reply: `found` (false for the top
or an unknown path), the resolved `path`/`id_path`, `model`,
`instance_count`, `contents` (`instance_count <= max_instances`) and
`nets`, built like the top view's (`topViewNets()`/`top_view_nets()`, the
same grouping by assigns, the same skipped nets) on the instance's model:
its instances' pins as `occurrences` under the instance's full path, and
the model's own ports the net reaches as `terms` -- the instance's pins,
seen from inside. `buildInstanceViewResponse()`/
`_handle_load_instance_view()`, shared cases in
`tests/data/top_view_protocol_cases.json` (and the anonymous file). The
viewer keeps the replies (`EquipotentialView::openInstance()`,
`applyInstanceView()`, `closeInstance()`; cleared with the view) and
draws, each frame, what `SchematicLayout::openInstances()` makes of the
shown nets and the opened instances' nets: joined where they share a pin
-- a shown net reaching an opened instance's pin goes on inside on the
net on that pin, an instance opened inside another joins its parent's
nets -- and the opened instance's own pins dropped (it has no box). A pin
whose net reaches nothing outside the instance is a `BoundaryPin` (an
occurrence under a made-up path, the instance's plus an id from
`kBoundaryIdBase`, never sent; its pin requests use the instance's ids
and term). With Show Hierarchy it stays where the box had it: on the
frame's edge (`InstanceShape::onFrameEdge`, inputs left, outputs right),
kept out of the placement and put level with what it leads to inside
(`stackEdgePins()`, as frame pins), drawn as a frame pin with an open
stub outside the edge -- a click loads its net outside. The bits of a
bus are one pin by the frame pins' rule (`groupBusBits()`,
`mergeEdgePins()`: together while they come from one pin and lead to the
same ones), keyed as the box's bus pin, so a double-click splits or merges
it and a bus expanded on the box stays so once opened. Without frames
it's a flag among the contents, placed like a box and turned into a
flag (`modelName` "port", a non-empty path) once laid out, but a
hierarchical pin's (`InstanceShape::hierPin`, set either way): notched,
in the hierarchical pin colors, its open circle past its outer end
(`kHierFlagStub`), clickable like the edge pin; SVG `class="hier-pin"`
with the instance's `data-path`/`data-id-path`, never `class="port"`.
Its request stays pending (the pin filled) until the net outside arrives:
its own entry on the inside net doesn't resolve it. The
frame of an opened instance shows "-", which closes it and every
instance opened inside it; any other frame (a module reached from inside
it) shows "+", which opens it. Over the cap nothing opens: the canvas says
why for a few seconds (and the Log), and its "+" is greyed
(`InstanceShape::openRefused`). Opening or closing keeps the instance
where it was on screen -- the "-" where the "+" was, zoomed out about it
only as far as the contents need
(`SchematicInteraction::keepPointInView()`, `OpenAnchor` in
`EquipotentialView.cpp`) -- and, like a pin click, keeps the other boxes
in their columns (layout hints), rather than re-fitting the whole sheet.
The glyph's hover (its own tooltip) comes before a pin's, as its click
does.

The converse: an instance drawn as a box (not opened) hides what is
inside it. A net reaching pins inside a box -- clicking the output of a
box whose driver is inside it, a trace going in -- reaches the box's pins
instead, read from the net's `graph` (the port edges into the box), so
the instance is never drawn twice, as a box and as the frame around a
leaf in it. `SchematicLayout::foldIntoBoxes()`, applied by
`renderSchematic()` before `openInstances()`; the boxes are every
instance a shown net lists a pin of, plus those shown on their own, less
the opened ones. A net with no graph is left as it is. A box pin whose net reaches
nothing inside the box (an input its module leaves unused) is listed
nowhere in the reply, not even when it's the pin clicked: the viewer adds
it from the reply's `start` (`EquipotentialView::addStartPin()`, on the
graph node of the box's parent design), so the wire reaches the box --
and likewise to a trace's first net (see `trace_driver_response`).

`diagnosis_response` is different: it's a **server push**, not a reply to a
request (a diagnosis run finishes on its own schedule), and it *annotates*
the already-loaded netlist rather than loading anything:

```json
{
  "response": "diagnosis_response",
  "items": [
    {
      "kind": "instance",          // "instance" | "net"
      "id_path": [3, 7],           // instance ids, root excluded; [] = top level (preferred)
      "path": ["u1", "u2"],        // instance names; used when id_path is absent
      "terminal": "Q",             // pin/port base name, no bus-bit suffix; "net" only
      "term_id": 2,                // or the pin's term id (preferred; an unnamed term's only name); "net" only
      "bit": 0,                    // with term_id, optional: one bit of a bus term
      "severity": "error",         // "info" | "warning" | "error"
      "message": "...",
      "source": "kepler-formal"    // free-form, shown in the UI
    }
  ]
}
```
Nothing upstream produces it yet (see Vision above), so the Python side
only relays a file or list it's given: the `naja-schematic --diagnosis
<json>` CLI and `Schematic.annotate()`/`show(diagnosis=...)` in notebooks
push it after each `root_response`; `scripts/test_server.py` sends a canned
example after `load_root` as a demo/test fixture. Native/standalone mode has no server at
all, so it gets diagnosis data via **File > Load Diagnosis JSON...**
(reads a `{"items": [...]}` file or a bare array through the same
`DiagnosisItem` parser) instead. An item with `id_path` matches that
instance only; one with only `path` matches by names, and never through
an anonymous (`""`) level. In Python, an item's `path` may also be a
naja `SNLPath` or a najaeda `netlist.Instance` (read through `pathIDs`,
without calling `netlist`), turned into both by `diagnosis_response()`.

Getting to one hierarchical instance works in both directions, keyed by
the same `id_path`/`path` pair as diagnosis items:

- **Host → viewer.** `focus_instance` is a server push,
  `{"response":"focus_instance","path":["u1","u2"],"id_path":[3,7]}`, from
  `Schematic.show_instance()` / `show(instance=...)` (which take a naja
  `SNLPath` or najaeda `Instance`, a list of ids, or a list of names), re-pushed after each
  `root_response` like diagnoses. With `"add": true` (`render.py`
  drawing several instances; needs `id_path`) the box is added to the
  view instead (`EquipotentialView::addOnResolve()`, as a review "go to"
  adds one) and the selection stays. The viewer answers it with a
  `resolve_instance` request carrying the same `path`/`id_path`,
  which both providers implement (`protocol.py`
  `_handle_resolve_instance`, `LocalSNLProvider::buildResolveInstanceResponse`).
  The reply looks like this:
  ```json
  { "response": "instance_resolved", "path": ["u1","u2"], "id_path": [3,7], "found": true,
    // path/id_path: the resolved instance's names and ids (the request's, as given, if not found)
    "instance": {                        // absent for the top design ([])
      "path": [["u1", 3, "Mod"], ["u2", 7, "AND2"]],   // [name, child_id, model] per level
      "design_ref": {...}, "primitive_type": "and", "has_instances": false, "has_sources": true,
      "terms": [ {"name": "A", "child_id": 0, "direction": 0}, ... ] } }  // expanded_instance_terms shape
  ```
  The viewer then:
  - clears the schematic and draws the instance alone with every pin open
    (`EquipotentialView::showInstance()`, parsed by
    `startInstanceFromResolved()`);
  - selects it (`SelectionStore`);
  - reveals it in the tree. `NetlistTree::reveal()` walks down the path,
    requesting each level's Instances/Primitives group as needed; it's
    asynchronous and `advanceReveal()` runs each frame.
- **Viewer → host.** There is one selected instance: click an instance row
  in the tree or a box/frame body in the schematic. Each change sends a
  notification with no reply,
  `{"request":"instance_selected","path":[...],"id_path":[...]}`, plus a
  `get_properties` for it. The notebook widget intercepts
  `instance_selected` into `Schematic.selected_id_path` (and
  `selected_path`, the names); `Schematic.selected` returns it as a
  naja `SNLPath` (raw API, like the whole package; empty for the top),
  and `on_select()` gives a callback (it
  observes the ids, so moving between anonymous siblings fires it). The other hosts only log it (`protocol.py`) or ignore it
  (`LocalSNLProvider`).

Selecting a net in the schematic (a click or right-click on its wires) sends
a notification with no reply too, `{"request":"net_selected","label":
"wreg0[5:0]","path":[...],"id_path":[...],"net_id":5,"bit":3}` -- the net as
`get_properties` addresses it (`bit` for one bit only) -- plus `"signal":
{"path":[names],"net":"wreg0"}` when a captured value given by net is shown on
it (`docs/signal_values.md`): the name it's captured under, which may be
another of the net's names. `"equipotential": true` (sparse) says the net was
selected across the whole hierarchy (Ctrl+click), the address staying the wire's
clicked. Hosts only log it (`protocol.py`); the in-browser
viewer hands it to the page.

**Show Value As** (a wire's menu, on a captured value of several bits) sets
its format, per net (`ValueFormat` in `SignalValueStore`, keyed by the
signal's names, never by ids). The viewer saves nothing: it sends the
notification `{"request":"value_format_selected","format":"ascii",
"signals":[{"path","net"}, ...]}`, and a host that keeps it sends it back as
`"format"` on the net's item (`demo/waves/waves.js` does, in localStorage).

`export_png` is its PNG twin, `{"response":"export_png","scale":3}`,
answered by `{"request":"png_exported","png":"<base64 PNG>"}` (`""`:
nothing drawn, or over `SchematicView::kMaxPngPixels`). render.py
intercepts it (`Renderer.render_outputs()`); the session doesn't.

`view_options` is a server push setting how the viewer draws, not what:
`{"response":"view_options","instance_label":"name|model|both",
"sink_rows":8,"max_sinks":32,"group_by":"model|hierarchy|role|pin",
"convergence_outline":true,"group_expressions":false}`, keys
absent kept (`ViewOptions::apply()`; `protocol.view_options()` validates,
`DEFAULT_VIEW_OPTIONS` mirrors the C++ defaults). Not cleared by a root
load; the session re-sends it after each `root_response` anyway, first.
render.py sends it in full at the start of every drawing. Also the View
menu (Instance Labels, Fanout) and the CLIs' flags. Fanout summaries are
pseudo-instances under a made-up path segment (id >= `kSummaryIdBase` in
`EquipotentialView.cpp`), never sent to the host; see `planFanout()`.
`convergence_outline` (`--no-convergence-outline`, View > Outline Trace
Convergence): the near-black outline of a box two visible traces go
through; never drawn on a box a style names (`StyleStore::instanceStyle()`),
since it reads as an error or a selection in a figure. Like the four
export decorations below, it's left out of `ViewOptions::layoutJson()`.
Four keys only decorate exports (SVG and PNG), never the canvas, and are
left out of `ViewOptions::layoutJson()` so changing them doesn't refit:
`"title"`/`"caption"` (text bands above/below the drawing, `\n` breaks
lines), `"legend"` (the colors actually drawn: one swatch + label per
wire tree, its style's label and drawn color when a style labels it,
else the trace's label and color -- each trace of a striped tree --
deduplicated, nothing for an unlabeled or faint wire;
`SchematicView::legend`, filled by `EquipotentialView`) and
`"hide_ui_glyphs"` (no open-pin stubs or "•••" dots,
`SchematicView::hideUiGlyphs` on the export copy). `export_svg()`/
`export_png()` take them as keywords too (`protocol.EXPORT_DECORATIONS`);
CLIs: `--title`, `--caption`, `--legend`, `--hide-ui-glyphs`.
`group_by: "role"` groups sinks by the receiving pin's naja role
(`fanoutRoleGroup()`: "clock", "reset", "set", "load", "enable", "scan",
"address", "select" (a mux's), else "data"), read from the sparse `"role"` on term and
occurrence entries: naja's `SNLDesignModeling::getTermRole()` in snake
case (`"clock"`, `"async_reset"`, `"enable"`, `"memory_write_enable"`,
`"async_load"`, ...), sent for every role but DataOutput and Other
(unset); `"data_input"` and `"async_load_data"` group as "data",
from the `SNLInstTerm` on occurrences (parameter-driven roles) --
`termRoleName()`/`setTermRole()` in `LocalSNLProvider.cpp`,
`term_role()`/`with_clock()` in `protocol.py`, kept in step (shared
cases: `tests/data/role_protocol_cases.json`). A pin naja
models as a clock with no role set counts as "clock". `"pin"` is the
older grouping: by pin name, clock pins together.

`export_svg` is a server push too, `{"response":"export_svg"}`, from
`Schematic.export_svg()` (`ViewerSession.export_svg()`): the viewer sets
`AppState::svgExportRequested` and, at the first frame its schematic shows
something, answers with a notification,
`{"request":"svg_exported","svg":"<svg ...>"}` -- what File > Export
Schematic as SVG... saves. The session intercepts it (like
`instance_selected`), keeps it as `svg` and calls the request's one-shot
callbacks; the widget also writes it to the `path` given. A notebook reads
it in a later cell or through the callback (e.g. updating a
`display_id` output), since comm messages reach the kernel between cells.

`show_net` is a server push too: a net drawn as a one-net trace (own
color, Traces tab row), as the tree's "Show Equipotential" does, from
`show_net(target, *, label=None, color=None, add=True)` (`ViewerSession`,
`ViewerServer`, `Schematic`):
```json
{ "response": "show_net", "id_path": [0, 0], "path": ["u_sub", "u_and"],
  "term_id": 2, "bit": 1,            // bit: bus bits only
  "label": "u_sub/u_and/O (net)",    // the Traces tab row
  "color": "#ff8800",                // optional: replaces the palette color
  "add": true,                       // false: clear the schematic first
  "trace": true }                    // optional: the pin's fan-in cone (trace_driver)
```
With `"trace": true` (`show_net(..., trace=True)`) the viewer sends a
tagged `trace_driver` instead, as the tree's "Trace to Driver" does, and
the `trace_driver_response` goes through `ShowNetStore::takeReply()` like
an `equipotential_response`; a net and a trace on the same pin are two
host nets. A viewer predating it ignores the key and draws just the net.
The pin is named by ids only (`id_path` + `term_id` + `bit`, what
`load_equipotential` takes; `path` is for display): the host resolves the
target -- a najaeda `Term`/`Net`/`Equipotential`, a naja `SNLOccurrence`,
`SNLInstTerm` (child of the top), top-level term or `SNLEquipotential`, or
an `(instance, terminal[, selector])` tuple, or the renderer's text/dict
pin forms -- with `session.net_pin()`, and validates the color (`trace_color()`: `#rrggbb`
or `(r, g, b)`, not near-black/near-white, like `TraceStore::setColor()`),
raising `ValueError` rather than pushing something that can't resolve. A
`Net` is drawn from a port of its design, else a cell (not assign) pin on
it; an equipotential from its first top-level port, else its first leaf
pin. The viewer (`ShowNetStore`, `AppLogic.cpp`) registers the trace and
sends a tagged `load_equipotential` for one net. A `bits` array lists the
chosen indices and uses one tagged `trace_driver` request, with
`fan_in: false` for a display of the start nets alone. The session keeps the pushes and re-sends them
after every `root_response`, after the focus: `show_instance()` and
`add=False` reset the kept list (both clear the view; `add=False` drops
the focus too), `design_changed()` empties it. Because of that re-send,
`ShowNetStore` skips a push for a pin it already shows as a host net,
gives a reply whose trace a focus cleared in flight its trace back (same
label and color), and `forget()`s its nets when the view is cleared (a
`focus_instance` push, an `add: false` push, the user's clears, a reload)
so their late replies aren't drawn. A tagged reply with `found: false`
logs the label. Native has no host, so `LocalSNLProvider` has nothing to
add (headless export has `--equipotential`).

`style_response` is a server push too: host styling, kept by the viewer
in `StyleStore` until the next one and cleared on every fresh
`root_response`/`root_loaded` (the host re-sends it after each, like
diagnoses):

```json
{ "response": "style_response",
  "items": [
    { "kind": "net",               // "net" | "instance" | "term"
      "id_path": [3], "path": ["drv_0"],   // as diagnosis items; [] = top-level port
      "terminal": "O",             // or "term_id"; "net"/"term" only
      "bit": 0,                    // optional: absent = every bit
      "color": "#1f77b4",          // "#rrggbb" or "#rrggbbaa"
      "width": 2.5,                // world units (SVG px at 1x)
      "fill": "#1f77b455",         // instances; translucent = tints the default fill
      "label": "copy 0" } ] }
```
A `net` item colors (and widens, and labels) every wire of each shown
equipotential with that pin among its ends (`StyleStore::netStyle()`), so
it must name a pin the viewer draws -- a leaf pin or a top-level port.
Its label is drawn above the wire right past the driver pin, in room the
layout makes for it (`SchematicLayout::netLabelPlaces()`,
`Port::netLabel`): part of the driver's footprint and a routing obstacle,
pushed past the instance name when level with its row; for a top-level
input port, every input port moves left and its wire reaches its channel
after the label. A driver whose wire leaves leftwards keeps the label on
the tree's longest horizontal run.
Python resolves every item (`session.style_response()`, `ValueError` on
a bad one) and sends a `net` item once per bit on its net's driver (a
top-level input/inout port, else an output leaf pin: the pin a trace's partial net
also lists), whatever pin or `target` named it: an instance or pin as
`show_instance()`/`show_net()` take, or -- what a JSON style file can
say -- `render`'s `--instance`/`--net` text (`"u1/u2"`, `"u1:A[3]"`,
`"y"`, `"u1:A[3:1]"`, matched against the design), a pin as a
`[instance, terminal(, selector)]` list or an address object with
`bit` or `bits`
(`session.style_target()`). `target` is the Python host's: the native
`StyleStore::parse()` refuses it. An `instance` item fills
the box (also gate symbols, port flags; module frames keep their
translucency), outlines it in `color`/`width`, and `label` replaces the
drawn name (`InstanceShape::label`, so the layout makes room for it). A
`term` item colors/widens one pin's tick and `label` replaces its drawn
name. Items on one object merge in order, field by field.

**Color precedence**, the same on screen, in File > Export and in both
headless exports (all draw `SchematicView` through the painter):
diagnosis colors > style colors > trace colors (a trace's own, the
convergence color and stripes) > the default ink; a style's width,
fill and label apply whatever the color; the selection outline/halo is
drawn on top. In code: `EquipotentialView`'s `applyInstanceStyle()`
(before the convergence outline), `applyPinStyle()` (`Port::styleColor`
under the diagnosis `Port::color`), and `styledWireColor()` (a diagnosis
color in `NetWire::color`, else `styleColor`, else `traceWireColor()`).
Hosts: `style()` on `ViewerSession`/`ViewerServer`/`Schematic`,
`show(style=)`, `export_svg(style=)`, `--style FILE` on the
`naja-schematic` server and `render` CLIs; natively `--style FILE`
(`loadStyleFile()`), kept by `--export`.

**Timing paths** (format and protocol: `docs/timing_paths.md`): a host push,
`timing_paths_response`, of the paths any static timing engine reported --
the viewer knows no engine, and nothing in the repo but `demo/timing/engine.py`
may depend on one. The viewer lists them (`TimingStore`, `TimingView`) and,
for the one drawn, sends `trace_path` with its points; the reply's nets hold
their drivers and the receivers the path goes on through only, endpoint
first. Both hosts resolve a point's flat name against the design
(`resolveFlatPin()`/`resolve_flat_pin()`, never split blindly) and find the
pins an engine leaves out (`pathNets()`/`path_nets()`); what nothing in the
design connects is a `gap`, never guessed. Python resolves every pin before
pushing (`session.timing_paths_response()`, `ValueError`). Drawing a path
replaces the view, so `timing_paths()` drops the session's focus and nets, and
`show_instance()`/`show_net(add=False)` re-send the paths with `"show": null`.
Shared cases: `tests/data/timing_path_protocol_cases.json`.

`design_changed` is another server push, `{"response":"design_changed",
"generation":N}`: the host replaced or edited the design, so every tree
node, instance id and schematic box the viewer holds may be stale -- or,
worse, name something else, since a new design can reuse ids. The viewer
runs `reloadNetlist()` (`AppLogic.cpp`; also what native File > Open uses:
new `NetlistTree`, schematic cleared *immediately* with `resetLayout()`
rather than the next-frame `clearNets()`, which would wipe a focus drawn in
the same frame) and sends `load_root`.

**Design generations** keep the two designs apart, in both directions. The
Python host numbers its designs (`ViewerSession.generation`, 0 at start,
+1 per `design_changed()`) and stamps *every* message it sends -- replies
and pushes -- with `"generation"`: the one current when the request was
answered. The viewer wraps its transport in `GenerationProvider`
(`src/GenerationProvider.h`, `main_wasm.cpp`; tested in
`tests/GenerationProviderTest.cpp`), which adopts the first generation it
sees, switches on a newer `design_changed` (drops an older/repeated one),
drops any other message stamped with a different generation (replies to
requests made for the old design), and stamps every outgoing request with
its current generation. `ViewerSession.answer()` drops a request stamped
with a non-current generation *unanswered and without effect* -- a stale
`instance_selected` never selects or reaches the host's callbacks, a stale
`get_properties` never queries the new design. Unstamped messages mean "no
generations" and pass on both sides: a viewer's first `load_root`, older
viewers/hosts, and `LocalSNLProvider` (no wrapper natively: it never swaps
the design under the viewer). A viewer whose first `load_root` is overtaken
by a `design_changed` gets two roots for the new design; `AppLogic` ignores
a `root_response` when the tree already has a root.

Atomicity is the host's half of the contract: the generation check runs
inside the session's `run` hook, so the host must swap the design *and*
call `design_changed()` in one critical section -- under `lock`
(`ViewerServer.replacing_design()` does both), or on the thread `run` hops
to. Then a request already queued behind the lock is checked after the
bump and dropped. The selection is also re-checked when recorded
(`_commit_selection`, in case a bump lands between answer and record) and
again when each callback is delivered (`_notify`): `ViewerServer` delivers
selection callbacks in order on one `naja-schematic-callbacks` thread
(`dispatch=`; the widget delivers inline), so a selection queued before a
`design_changed()` is never delivered after it. `design_changed()` also
replaces the kept diagnoses/focus (they name the old design) with the ones
passed, resolved against the new design, and clears the selection
(`on_select` callbacks get `(None, None)`). `tests/test_design_generations.py`
covers delayed selections, requests queued behind the swap and several
viewers deterministically; the netlist there is "replaced" by itself, the
worst case where every stale id still resolves.

**Reviews** (full design: `docs/review_format.md`): threads on netlist
objects, shared asynchronously through a directory committed with the
design. The host owns the files (Python: `review.py`, `--review DIR`,
`review=`; not yet `LocalSNLProvider`) and pushes `review_response` after
each `root_response` and every write; the viewer sends `review_add_thread`
(an anchor by ids: instance `id_path`, `term_id`, `net_id` from
`nets_response`, optional `bit`) and `review_add_event` (reply, status), and
a refused write comes back as `{"response":"error","request":"review_..."}`.
Objects are identified by naja ids only, never by names: a thread is pinned
to the netlist it was written on, stored in the review as a naja-if
snapshot named by naja's content hash (`NLUniverse.getContentHash()`:
a reloaded snapshot keeps it, a fresh load of the
sources keeps it only if naja assigns the same ids), and only drawn when the
host resolves it `exact` on the loaded design (`other_snapshot` threads are
listed, not drawn). A thread can't be opened while the universe holds
several design DBs (a snapshot is the top DB's dump).

`get_properties`/`properties_response` is a general name/value inspector for
whatever object the UI asks about — an instance (including the top design
itself), a term/pin, or a net — answered by both `LocalSNLProvider`
(`buildPropertiesResponse()`) and `protocol.py` the same request/
response way as `load_terms` etc. (unlike `diagnosis_response`, it's not a
push). The object is identified the same way `DiagnosisItem` identifies
things — an `id_path` and/or a name `path`, root excluded — and both
backends resolve it by walking down from the top design:

```json
// request
{
  "request": "get_properties",
  "kind": "instance",        // "instance" | "term" | "net"
  "id_path": [3, 7],         // instance ids (preferred); "instance": path to the object itself ([] = top design);
                              // "term"/"net": path to the *containing* instance ([] = a top-level port/design net)
  "path": ["u1", "u2"],      // instance names, used when id_path is absent
  "terminal": "Q",           // "term" only: pin/port base name, no bus-bit suffix
  "term_id": 2,              // "term" only: the term's id, preferred over "terminal" (an unnamed term's only name)
  "net": "internal_bus",     // "net" only: net base name, no "[bit]" suffix
  "net_id": 5,               // "net" only: the net's id, preferred over "net"
  "bit": 3                   // "term"/"net" only, optional: a specific bus bit
}
// response
{
  "response": "properties_response",
  "subject": "u1/u2",        // human-readable label for the object, shown as a heading
  "properties": [ {"name": "Name", "value": "u2"}, {"name": "ID", "value": "7"},
                  {"name": "Model", "value": "AND2"}, ... ]   // Name is "" for an anonymous instance
}
```
An unresolvable path or unknown terminal/net yields an empty `properties`
list (not an error) — same "no properties" semantics as an object that
legitimately has none. Reachable from the tree (right-click an instance,
term/bus-bit row, or net/bus-net-bit row → "Show Properties") and from the
schematic (right-click an instance box); see `NetlistTree.cpp`'s render()
and `EquipotentialView.cpp`'s canvas context menu. Nets have no direction,
so unlike a term's properties there's no "Direction" entry, and nets don't
offer a schematic-side "Show Properties" entry point (only terms/instances
appear as boxes/pins there).

**Source references** (full design: `docs/source_information.md`). naja keeps, per object, an optional *declaration*
(where it's written in the loaded input: a gate's netlist line, an
instance's instantiation, a design's definition) and ordered *origins*
(upstream RTL, e.g. Yosys `src`), each qualified by provider/language/
representation (`""` = unknown -- shown as is, never inferred, same rule as
gate types), plus the older unclassified legacy slot (`getSourceLoc()`).
SV and gate-level Verilog fill declarations; Yosys `src` becomes origins
only when asked (`--yosys-src`, `yosys_source_attributes`: naja never
guesses provenance). Entries carry a sparse `"has_sources": true`
(instances: own references -- `hasSourceReferences()`, allocation-free --
or legacy, or the model's declaration; a bus: itself or any bit) -- this
replaced the old inline `source_loc`. `get_sources`
takes the `get_properties` address and answers `sources_response` with
`subject`, the address echoed, and `sources`: `declaration`, `origin`s
(with `index`), `model_declaration` (instances), `legacy` only when there's
no typed reference; a bus bit without its own falls back to its bus's.
`load_source` names one entry (address + `role` + `index`), **never a
path**: the host reads only files the design references -- first through
each source map whose FROM prefixes it at a path boundary (if a file is
there), then an absolute path as is, a relative one under each source root
then the current directory (`resolveSourceFile()`/`resolve_source_file()`,
Python groups roots and maps as `protocol.SourcePaths`), whole up to 4 MiB of
text, else the lines within 500 of the reference (`first_line`,
`truncated`). A file is read as naja reads its inputs: gzip-compressed
(a netlist loaded as `.v.gz`, so its gates are declared in it) is
recognized by its content, never its name, and sent as its text
(`readSourceText()` through naja's `openTextFile()`,
`read_source_window()`/`open_source_text()`); a damaged one is `found:
false`. Both backends: `requestSources()` in `LocalSNLProvider.cpp`,
`request_sources()` in `protocol.py`; shared cases in
`tests/data/source_protocol_cases.json`, on a Yosys-style gate netlist
both runners load with naja's Verilog loader (add one when changing
either), and `gzip_source_protocol_cases.json`, the same netlist
gzip-compressed (skipped in Python until najaeda loads gzip inputs). The raw Python API is read-only for sources, so Python tests get
source data by loading files, never by setting it.
The tree (flagged rows) and schematic boxes (and module frames, always)
offer "Show Sources"; the reply fills the "Source" tab, opens the first
entry's file, and grows the tab panel (under the schematic) to 45% of the height once
(`AppState::growSourcePanel`; never shrinks it). A found `source_response`
also says `"stale"`: the file was modified after the design was loaded
(`LocalSNLProvider::loadedAt_`, stamped in `freshDB()`/`setDB()`;
`SourcePaths.loaded_at`, stamped by `ViewerSession` at start and on each
`design_changed()`), so naja's ranges may not match it -- the Source tab
shows a warning. naja keeps no file hashes, so modification time is the
check. A found `source_response` also carries `path`, the absolute
path the host read, used by the native "Open in Editor".

`find_source` is the reverse, from lines of a file to the design:
```json
{ "request": "find_source", "file": "/d/rtl/alu.sv", "line": 8, "end_line": 8,
  "add": false }              // echoed: add to the view rather than replace it
{ "response": "find_source_response", "file": ..., "line": ..., "end_line": ..., "add": ...,
  "kind": "instance",         // or "net"; absent when nothing was found
  "total": 240,               // matches over the whole hierarchy, exact
  "instances": [...],         // the first 100, as instance_resolved's "instance"
  "nets": [...],              // equipotential bodies (at most 500)
  "referenced": true,         // the design has something from this file
  "stale": false }            // the file changed after the design was loaded
```
Found, the first of these there is: the instances with a range (declaration,
origin, else legacy) on the lines, those that fit them the most closely --
within them, else the fewest lines around them, so the operators of a line
and not the always block's flops, but the flops on a line with nothing
narrower; else the instances of a module whose definition starts there; else
the named nets declared there, whole. `nets` for instances are the wires
between them, partial as a trace's (receivers among them only). `file` is a
path on the host, or as recorded: each recorded file is resolved once and
compared as a file, and is never read. `buildFindSourceResponse()`,
`_handle_find_source()`; shared cases in `find_source_protocol_cases.json`
(RTL) and `source_protocol_cases.json` (a netlist and its RTL). The viewer
draws the reply (`showFoundSource()` in `AppMessages.cpp`): one instance is
selected; added ones are highlighted until the selection changes, their
enclosing closed boxes opened (`EquipotentialView::showFound()`); declared
nets are a colored trace. Sent by the Source tab's context menu
(`SourceStore::findRequest()`) and by the VSCode extension. Known gaps: a line
that is only `assign a = b`, or drives nothing kept, finds nothing; a pin wired
by a partial net isn't open, as in a trace.

`get_source_ranges` (`{"instances": [id_path, ...]}`) answers
`source_ranges_response` with each instance's origins as ranges
(`{"id_path", "found", "origins": [{"file", "line", "column", "end_line",
"end_column"}]}`, request order; not found or the top: `found: false`; at
most `kMaxSourceRangeInstances`/`MAX_SOURCE_RANGE_INSTANCES`, 5000): the
bulk fetch behind grouping RTL expressions (`ExpressionGroups` under Core
modules), sent only while `group_expressions` is on.
`buildSourceRangesResponse()`, `_handle_get_source_ranges()`; shared case
in `source_protocol_cases.json`.

### Core modules (`src/`)

The main window (`appFrame()`) is two columns, each with its own
horizontal splitter: on the left (`LeftColumn.h`: at most a third of a
narrow window, unless dragged wider) the hierarchy tree over the selection
panel, on the right the schematic over the tabs (Equipotential, Traces,
Review, Source, Properties, Log). The selection panel
(`NetlistTree::renderSelectionPanel()`) lists the signals of the
selected instance (of the top, when none is) as one list: its pins (the
top's ports), each after its direction's glyph (`rowGlyph()`: an arrow
to the side of a box it's drawn on, also in the tree), then its internal
nets only -- a net flagged `port` in `nets_response` is the port again,
so it isn't listed twice. Rows are the tree's own term/net nodes, drawn
by the same `NetlistTreeNode::render()`, so their menus, badges and
colors are the tree's. Above them, a name filter (`panelFilter`,
`nameMatches()`: a case-insensitive substring, or a glob with `*`/`?`)
and a Show dropdown like the tree's, checking Inputs/Outputs/Inouts/
Internal (`panelShow*`, static so a reload keeps them). The tree and the panel each keep their own reveal
state (`RevealView`: rows to open, row to scroll to); the row a leaf
reveal (review Go To) ends on is drawn in the panel whatever the filters,
a port's net included. Tests: `SelectionPanel` and `PanelFilter` in
`tests/SelectionTest.cpp`.

- **`NetlistTree`** — the design hierarchy tree (instances, terms, nets, bus
  bits), lazily populated by provider requests as nodes are expanded.
  An instance's `Instances` group has no row of its own
  (`NetlistTreeGroupNode::isInline()`): its children are drawn straight
  under the instance, before the Pins/Nets/Primitives groups (the
  user's instances first, those groups last), and opening
  the instance loads them, so each hierarchy level is one indent deep
  (`TreeReveal.SubInstancesAreDrawnUnderTheirParent`).
  Sibling rows are drawn by `NetlistTree::renderRows()`, which steps over
  runs of closed rows outside the window's visible area at their height
  at once, as a list clipper does, without looking at each, so a level
  with hundreds of thousands of instances costs per frame what its
  visible rows do; the selection panel uses it too. Only the exceptions
  are drawn wherever they are: open rows, a row a reveal opens or scrolls
  to, a row whose menu is open. They're found by id from what each view
  (`RevealView`) records as it draws: `open` (a row opens or closes only
  while drawn, so this is ImGui's open state without asking it per row)
  and `menuRow`; a row's index is its `levelIndex_` in its parent's
  children (`addChild()`), or, in the panel's filtered list,
  `PanelRows::positions`. A skipped run is as wide as the widest of the
  level's rows when last drawn (`NetlistTreeNode::childWidth_`), so the
  horizontal extent doesn't shrink as long names scroll away. Tests:
  `TreeReveal.OffScreenRowsAreSkippedAtTheirHeight`,
  `TreeReveal.OffScreenRowsKeepTheirWidth`,
  `TreeReveal.OffScreenRunsAreNotVisitedRowByRow` (through
  `rowsVisitedForTesting()`), `TreeReveal.AnOpenRowKeepsItsContentsWhenScrolledAway`,
  `TreeReveal.AContextMenuKeepsItsRowWhenScrolledAway`,
  `SelectionPanelRows.OffScreenRunsAndAnOpenBus`.
  The panel's **Show** dropdown (`NetlistTree::renderFilterMenu()`, top
  right) hides each instance's Pins/Ports, Nets and Primitives groups
  from the tree (`showTermsInTree`/`showNetsInTree`, off by default,
  `showPrimitivesInTree`, on; static so a reload keeps them); the nodes
  still exist and the selection panel shows pins and nets either way.
  Filtered when drawn (`showsInTree()`), an instance with nothing else
  left is drawn as a leaf. A reveal through a hidden group stops the tree
  where it's hidden -- at the parent of a primitive, at the instance for
  a pin or net row -- and goes on for the panel. Tests:
  `TreeFilter.PinsAndNetsAreHiddenByDefault`,
  `TreeReveal.HiddenPinsAndNetsAreNotDrawnInTheTree`,
  `TreeReveal.ALeafRevealWithPinsHiddenGoesToThePanel`,
  `TreeReveal.HiddenPrimitivesLeaveTheModuleHierarchy`.
- **`GUIData`** — top-level UI state container (the netlist tree plus the list
  of currently-displayed `Equipotential`s).
- **`SchematicView`** / **`EquipotentialView`** — the two main render panels;
  operate on the renderer-side types in `Types.h` (`InstanceShape`, `Port`,
  `NetWire`, `RenderEquipotential`) as opposed to the wire-format types
  (`InstanceResponseJson`, `TermResponseJson`, `Equipotential`, ...) also
  defined there.
- **`Console`** — the app's log: `Log()`/`Warn()`/`Error()` echo where
  they always did (stdout/stderr natively, the browser console in WASM)
  and keep the last `kMaxEntries` lines, one entry per line, for the Log
  tab; `record()` keeps a line without echoing it (naja's own messages,
  which its logger already prints: `main_native.cpp` adds a
  `naja::log::addCallbackSink()` for them). Thread-safe, since designs load
  on a worker thread. `tests/ConsoleTest.cpp`.
- **`LogView`** — the "Log" bottom-panel tab: `Console`'s lines filtered by
  level, colored by `Theme::warningText`/`errorText`, Copy and Clear,
  following new lines while scrolled to the bottom. The tab reads
  "Log (n)" for errors since it was last shown, and comes forward when a
  design load fails (`AppState::focusLogTab`).
- **`DirectionInference`** (native) — directions for the pins naja left
  `Undefined` (unknown cells), inferred from connectivity; see "Unknown
  cells" under Wire protocol. Mirrored by `infer_unknown_directions()` in
  `protocol.py`.
- **`DesignLoader`** (native) — runs one `LocalSNLProvider` load on a
  worker thread so the window keeps drawing: `startDesignLoad()` in
  `AppLogic.cpp` (File > Open and a design given on the command line; the
  headless `--export` loads synchronously) shows a "Loading design" modal
  with naja's progress (`NajaProgress`: stage, detail, current/total; an
  indeterminate bar when total is 0) and Cancel, which makes naja's next
  report throw `NajaCancelled`. While it runs the provider drops requests
  (`LocalSNLProvider::setLoading()`): nothing else may touch naja. Once
  done, `finishDesignLoad()` reloads the tree and schematic and runs the
  caller's follow-up (the CLI's `--diagnosis`/`--style`). A load that fails
  or is cancelled keeps the design loaded before (`runLoad()` puts the
  previous DB back) and logs why. In the browser there's no thread: the
  load runs on the main thread from `takeResult()`, once the dialog has
  been drawn (`kBrowserFramesBeforeLoad`), and can't be cancelled
  (`kCanCancel`). SystemVerilog and VHDL loads write no
  `naja_sv_diagnostics.log`/`naja_vhdl_diagnostics.log`: the diagnostics
  are logged, so they reach the Log tab. `tests/provider/DesignLoaderTest.cpp`.
- **`WebSocketClient`** — low-level Emscripten WebSocket binding used by
  `WebSocketProvider`.
- **`DiagnosisStore`** — global static store (same pattern as
  `EquipotentialView`) for the current `diagnosis_response`/loaded-JSON
  diagnosis set. Indexes items by instance path and by (path, terminal) net
  key; `NetlistTree` and `EquipotentialView` query it during rendering to
  tint flagged instances/pins/wires and show tooltips — see `instanceColor()`
  /`netColor()` in `src/DiagnosisStore.h`. Cleared on every fresh
  `root_response`/`root_loaded` (stale diagnoses reference the old design).
- **`DiagnosisView`** — renders the flat diagnostics list into the
  bottom-left panel in `AppLogic.cpp`.
- **`SearchStore`** / **`SearchView`** — the instance search (see
  `search_instances` under Wire protocol): the store holds the query and the
  last results, sends one search at a time, `kDelay` after the last
  keystroke, ignores a reply to any but the last, and on a fresh
  `root_response` drops the results and searches again; the view is the
  floating Find Instance window. A row clicked, or reached with Up/Down in
  the pattern box, becomes the selection (which reveals it in the tree);
  Enter or a double-click also `focusObject()`s it, adding its box to the
  view. `tests/SearchTest.cpp`.
- **`PropertiesStore`** — global static store (same pattern as
  `SourceStore`/`DiagnosisStore`) for the name/value list from the most
  recent `properties_response`. Cleared on every fresh
  `root_response`/`root_loaded`.
- **`PropertiesView`** — renders the current `PropertiesStore` contents as a
  two-column name/value table into the "Properties" bottom-panel tab.
- **`SourceStore`** — global static store (same pattern) for the "Source"
  tab: the last `sources_response` (subject, the object's address, its
  `SourceRef`s; `loadRequest(i)` builds the `load_source` for one) and the
  shown file (`source_response`: lines, `first_line` offset, the reference
  range; `highlightBytes()` gives the byte span to shade per line, by the
  1-based inclusive columns, never inventing an unknown end). Cleared on
  every fresh `root_response`/`root_loaded`.
- **`SourceView`** — renders `SourceStore` into the "Source" tab: the
  reference rows (click to load one) above the file, shown in a read-only
  [ImGuiColorTextEdit](https://github.com/goossens/ImGuiColorTextEdit)
  editor (submodule; `TextEditor.cpp` is in `CORE_SOURCES`) drawn with the
  embedded monospace Cousine font (`CousineFont.h`, loaded in
  `setupFonts()`): coloring by `VerilogLanguage`, find (Ctrl+F), copy, the
  reference's range as a background squiggle (byte columns converted with
  `SourceStore::glyphIndex()`), line markers for it and the object's other
  references into the same file, line numbers offset by `first_line` for a
  windowed file. Native only: "Open in Editor" runs
  `$NAJA_SCHEMATIC_EDITOR`, else VS Code (`code` on PATH, else the CLI in
  the app bundle), else `open`/`xdg-open` (`SourceStore::editorPattern()`,
  `editorCommand()`, path shell-quoted) on a worker thread, and shows its
  result or error next to the button.
- **`VerilogLanguage`** — the editor's Verilog/SystemVerilog language
  definition: keywords, types, `` ` `` directive lines, comments, strings,
  `$system` tasks, escaped identifiers and sized/based numbers (its own
  tokenizers, `tests/VerilogLanguageTest.cpp`). Coloring only, not a parser.
- **`TraceStore`** — global static store (same pattern) for the driver
  traces in the schematic: id, label (the start pin), palette color,
  visibility. A trace is registered when its `trace_driver` request is sent,
  and forgotten when the view is cleared (`GUIData::clearEquipotentials()`).
- **`TimingStore`** — global static store (same pattern) for a timing
  engine's paths: parses the push or file, builds the `trace_path` request
  (`request()`), resolves its points from the reply (`takeReply()`, -1 for
  one not wanted any more; `forget()`, called by `ShowNetStore::forget()`).
  `syncStyles()`, each frame, shades the cells and labels the nets by delay
  while the path's trace is shown, as `StyleStore::setUnderlay()` items,
  which host styles merge over; their labels are `StyleAttrs::annotation`
  (at the driver only, no legend entry). `showTimingPath()` in
  `AppMessages.cpp` draws one. `tests/TimingStoreTest.cpp`.
- **`TimingView`** — the "Timing" bottom-panel tab, there once paths are: the
  paths, and the points of the one drawn.
- **`ShowNetStore`** — global static store (same pattern) for the nets a
  host pushed with `show_net` (see Wire protocol): turns a push into a
  tagged `load_equipotential`, or `trace_driver` for `"trace": true`
  (`request()`), maps its reply's `trace_id`
  (`takeReply()`: re-registers a trace a focus cleared in flight, -1 for a
  forgotten net), and `forget()`s them when the view is cleared.
  `tests/ShowNetStoreTest.cpp`.
- **`TraceView`** — the "Traces" bottom-panel tab: one row per trace, to
  show/hide it, change its color or remove it. Clicking the color swatch
  opens a popup (palette swatches, a color picker, Reset); a picked color
  is stored as `Trace::customColor` over the palette `style`, and
  `TraceStore::setColor()` refuses a near-black one (the convergence
  color, so shared gates stay unambiguous) and a near-white one (invisible
  on the white canvas).
- **`ReviewStore`** — global static store (same pattern) for the review
  threads the host last pushed (`review_response`; see "Reviews" under Wire
  protocol): parsed threads, `writable`/`author`, the last refused write.
  `instanceThreads()`/`termThreads()`/`netThreads()` match an object by
  ids only (`id_path` + term/net id, optional bit), and only threads the
  host resolved `exact`; `openCount()`/`openColor()` give the badges.
  Builds the `review_add_thread`/`review_add_event` requests and their
  anchors. Cleared on every fresh `root_response`/`root_loaded` (the host
  pushes the review again after it).
- **`ReviewView`** — the "Review" bottom-panel tab (open/all filter; a
  thread's comments, Reply, Resolve/Won't Fix/Reopen, Go To for an exact
  one, the snapshot id for one on another netlist). Clicking an exact
  thread (or Go To) runs `ReviewView::goTo()`: it selects the thread's
  instance and leaves a `GoTo` that `appFrame()` takes next frame, to
  `NetlistTree::reveal()` the object with a `RevealLeaf` (on into the
  instance's Terms/Nets group to the term, bus bit or net row, highlighted)
  and `EquipotentialView::focusObject()` it: pan to the box or pin if
  drawn (a pin flashes), else add it without clearing the view -- a pin
  with a bit by `load_equipotential`, an instance (or an instance's term
  with no bit, maybe a whole bus) by `resolve_instance`, whose
  `instance_resolved` `takeAddOnResolve()` marks as added rather than
  replacing the view -- then pan once it's drawn. Net threads go to the
  tree only.
  and the modal Add Comment dialog (`openComposer()`, drawn by
  `renderComposer()` at the top level each frame), opened by
  `commentMenuItem()` from the tree's instance/term/net menus and the
  schematic's box and pin menus -- only shown when the host is writable.
  The tree shows `[n]` open threads after a row, the schematic a numbered
  disc on a box's corner (`InstanceShape::reviewOpen`) and next to a pin
  or on a top-level port's flag with threads on its term (`Port::reviewOpen`,
  `ReviewStore::pinThreads()`: that bit's threads plus the whole term's; a
  merged bus pin, every bit's), drawn through the painter. Hovering a tree
  row or a disc lists them; clicking a disc opens one in the Review tab
  (`ReviewView::showThreads()`, `SchematicView::reviewBadges()` hit-tests
  the drawn geometry). Net threads have no schematic badge: a wire tree is
  an equipotential across the hierarchy, which no net id names.
- **`StyleStore`** — global static store (same pattern) for the host's
  `style_response` (see Wire protocol): items indexed by instance path
  per kind, merged in push order; `instanceStyle()`, `termStyle()`,
  `netStyle(const Equipotential&)`. Queried by `EquipotentialView` while
  building shapes (so styles reach SVG exports), cleared on every fresh
  `root_response`/`root_loaded`. `tests/StyleStoreTest.cpp`.
- **`SelectionStore`** — global static store (same pattern) for the one
  selection: an instance, by `InstancePath` (`{}` = top), or a schematic
  net, by `SchematicNetRef` (the pin its wire tree starts from: instance
  path + pin name, or a top-level port name) -- selecting one drops the
  other. An instance is set from the tree, the schematic or a host
  `focus_instance`, and drawn highlighted in both views. A net is set by
  clicking its wires in the schematic (`SchematicInteraction::pickWire`,
  tried after pins and before box bodies): the net in that module, or with
  Ctrl (`isWholeNet()`) every wire tree of the same equipotentials across
  the hierarchy (`NetRoute::equis`). What's kept is the nets' ids
  (`selectedNets()`; for a whole net, all of its equipotential's seen so
  far), not the pin the wire started from, so opening or closing instances
  and splitting buses keep the selection (`markSelectedRoutes()`; tests
  `NetSelection.*`). It's drawn with a halo
  (`NetRoute::selected`), a ring marking its driving end
(`NetRoute::startAt`); a wire's menu offers Go to Driver, which follows
the net back through frame pins (`routeDriver()`). Its listener (installed in `AppLogic.cpp`) reports
  each instance change to the host. `NetlistTree` reveals selections made outside it by comparing
  `revision()`. Cleared on every fresh `root_response`/`root_loaded`.
- **`EquipotentialTree`** / **`EquipotentialTreeView`** — the "Equipotential"
  tab: `build()` turns one `Equipotential` into its modules (nested by
  instance path, from the `graph`, else from the pins' paths), each with the
  net's local names, the module's own pins it crosses and the pins it
  reaches, drivers first; the view draws them, the first net open, keeping
  built trees by `Equipotential::serial`. A click selects the instance
  (`Origin::Equipotential`: its properties don't take the panel,
  `AppState::quietProperties`), a double-click goes to the object:
  `NetlistTree::reveal()` and `EquipotentialView::focusShown()`, which never
  adds to the view -- a pin that isn't drawn pans to the innermost box or
  frame around it. Readers are "listed" ones: a trace's nets hold only
  those it came through. `tests/EquipotentialTreeTest.cpp`.
- **`SchematicLayout`** — the schematic's pure geometry, split out of
  `EquipotentialView` so it's unit-testable without ImGui frames or a
  provider (`tests/SchematicLayoutTest.cpp`). It follows the classic
  schematic-generation pipeline and is recomputed from scratch every frame (deterministic, so
  nothing moves unless the inputs change) -- except routing, the bulk of
  the cost, which `RouteCache` reuses while its inputs compare equal
  (`g_routeCache` in `EquipotentialView.cpp`, cleared with the view):
  - `symbolGeometry()`: symbol sizes, and pins on a `kPinPitch` grid (gate
    inputs centered on the output, box pins down from the top).
  - `layeredPlacement()`: Sugiyama-style placement. It breaks cycles, assigns
    longest-path levels, orders each column by barycenter, then places heights
    by isotonic regression so connected pins line up (straight wires).
    Stability: a `PlaceNode` may carry a hint (an earlier layout's
    `Placement::logicLevel` and `pos.y`); hinted nodes keep their columns
    (grouped and chained, `hintedLevels()`), their order in a column and
    their heights, and the rest is fitted around them. With no hints the
    result is exactly the unhinted layout (`StablePlacement` tests).
  - `stackPorts()`: top-level ports on the sheet's left/right edges.
  - `routeNets()`: one orthogonal tree per driving pin. Trunks go in the
    box-free channels between columns (each as wide where its trunks run
    as the boxes level with them allow, a box far above or below never
    squeezing it; clear of the pin ticks), on distinct tracks that respect
    channel routing's vertical constraints, plus a spine that detours around
    boxes, labels and other spines. Spines going round the same way nest
    (the net with outer pins gets the outer row, swapped after placement
    when both rows are free), and trunks on neighboring tracks swap when
    that crosses fewer wires. Junction dots mark real branch points.
    Channels are strips free of boxes over the whole sheet, so a box
    outside a frame (a sibling below it, in its column) can close every
    strip between a pin in the frame and the next thing in it: a net whose
    home is the frame then takes the frame's own channel, computed from
    what's in it, when the sheet's doesn't meet it.
    A net's spine stays in its home frame (`RoutedNet::home`: the innermost
    a confined net is inside, else the innermost holding all its pins)
    when a row there is free; else it runs past an edge, and
    `fitRegionsToRoutes()` grows the frame (and those around it) to hold
    it, so a frame always encloses its wiring.
  - `layoutHierarchyGroups()`: module frames (with room for their pins,
    and empty frames for feed-throughs); `splitNet()`: a net's segments
    and frame pins (see `"graph"` under Wire protocol).
  - `openInstances()`: the nets drawn once instances are opened, each
    with a graph (`composeOpenedGraph()`), so they split at frame pins as
    nets reached from inside do (see `load_instance_view` under Wire
    protocol). Joined again only when the shown nets (compared whole) or the
    opened instances (by `OpenedInstance::serial`) change:
    `OpenedViewCache`, cleared with the view. The `EquipotentialView` tests
    run with its checking on, which joins afresh at every reuse and fails
    on any difference.
  - `foldIntoBoxes()`: a net's pins inside a box drawn closed, moved
    onto the box's pins (see `load_instance_view` under Wire protocol).
  - Fanout: `layeredPlacement(..., maxSinkRows)` deals a column's sinks
    (nodes driving nothing placed) into a grid of columns, each its own
    level, with a band of rows per driver (a sink's nearest one): every
    band starts in the grid's first column and is placed level with its
    driver, `kBandGap` under the band above, so no net's wire crosses
    another net's sinks (`MultiDriverFanout` tests in
    `tests/FanoutTest.cpp`). Sinks a crossing-reduction sweep can't tell
    apart (the loads of one pin) follow the bits of a merged bus pin
    (`PlacePin::sub`; a frame pin tied with others on such a pin goes in
    the order of what its outer face leads to), then keep `PlaceNode::rank` order: the
    natural order of their names (`naturalLess()`/`naturalPathLess()`,
    `lut_111` before `lut_1037`), summaries last; the receivers
    `planFanout()` sees are sorted the same way, so the first max_sinks
    drawn are the naturally first. `planFanout()` picks which sinks of a wide net are drawn and
    gathers the rest into groups (never a driver, a pinned instance, an
    expanded group or a group of one). A wire tree reaching a summary is
    drawn dashed (`NetRoute::partial`, world-anchored dashes over any trace
    stripes, solid once the gaps are under `kMinPartialGapPx`; SVG
    `data-partial="true"`). The model label is a `kNameH` row
    under the symbol (`shownModel()`, `modelRect()`, `footprintHeight()`).

  Changes to how the schematic is laid out belong here, with a test;
  `EquipotentialView` only turns the result into drawn shapes, and
  `SchematicView` draws them. A gate symbol's body fills its box exactly, so
  pin ticks always touch it. Pin names go inside boxes, none on gates, and
  instance names above. An instance name is part of its symbol's footprint
  (`footprintWidth()`, `nameRect()`): columns, module frames, the sheet's
  edges and the fit bounds make room for it, and it's a routing obstacle,
  so it never overlaps a box, another name or a wire. The view measures it
  with its font (`instanceNameWidth()`); past `kNameMaxW` it's shortened in
  the middle (`shortenMiddle()`), and layout and drawing use the same text.
- **`ExpressionGroups`** — grouping RTL expressions (View > Group RTL
  Expressions, `ViewOptions::groupExpressions`, `--group-expressions`,
  `group_expressions`; off by default). An RTL statement lowered to many
  operators is drawn as one box, from today's metadata only: the
  operators' origins (fetched in bulk by `get_source_ranges`, cached in
  `g_sourceRanges` until `resetLayout()`) and the nets in view. Two
  combinational operators (`isExpressionOperator()`: never a flop, whose
  origin is its whole always block, nor an unknown cell) of one
  hierarchical instance are grouped when one drives the other and one of
  the reader's origins contains one of the driver's (same file, known
  ends; equal counts, a shared line alone never does;
  `planExpressionGroups()`). A collapsed group is a box at a made-up path
  (`kExpressionIdBase`, never sent to the host) named after its root's
  widest origin (`file.sv:12-14`), with one pin per net crossing it, named
  after the net (bus bits merge into one pin), whose `pathIds`/`term` stay
  the operator pin's, so pin actions reach the real pin; nets inside it
  aren't drawn (`groupExpressionNet()`, applied in `renderSchematic()`
  after `openInstances()`). A double-click or Expand Expression draws it
  as its operators in place (`setExpressionExpanded()`, layout hints);
  Show Sources asks for the root operator's. Known gap: nothing says what
  kind of statement a range is, so the muxes of a whole `always_comb`
  case block group into one box spanning it. `tests/ExpressionGroupsTest.cpp`,
  `RtlExpressionsGroupIntoOneBoxAndExpandInPlace` in
  `tests/EquipotentialViewTest.cpp`.
- **`UiScale`** — `setUiScale()`: the size of the app's own text and
  spacing (`style.FontScaleMain` + `ScaleAllSizes()` from the default
  style, never compounded; fonts are dynamic, so text stays crisp). View >
  Text Size (applied at the start of the next frame), native
  `--ui-scale`, `$NAJA_SCHEMATIC_UI_SCALE`. Schematic labels are drawn at
  explicit world sizes, so they ignore it (their size follows the zoom), as
  do exports. UI sizes (dialogs, popups, swatches) are written in font
  units (`ImGui::GetFontSize()`), never pixels, so they grow with it;
  `sameLineIfFits()` in `AppLogic.cpp` wraps a dialog's Browse buttons
  rather than pushing them out of reach. `tests/UiScaleTest.cpp`.
- **`Theme`** — the color themes (`Classic`, the default: ImGui's dark
  panels and a white sheet; `Light`; `Dark`), panels and schematic
  together: View > Theme, native `--theme`, `$NAJA_SCHEMATIC_THEME`.
  `setTheme()` applies ImGui's light or dark style (`setUiScale()`
  re-applies it, since it resets the style); the Source tab's editor
  palette, the scroll sliders and the pin-direction text colors follow
  `theme()`. The schematic's colors are a `SchematicPalette`, held by
  each `SchematicView` (`colors`, paper by default) and installed by
  `render()` for the drawing helpers (`pal()` in `SchematicView.cpp`);
  `EquipotentialView` sets the theme's on the view it shows, and
  `exportSheet()` puts paper back, so SVG/PNG exports and the headless
  renderers never depend on the theme. Shapes are built with the paper
  wire and convergence colors (`kPaperWireColor`,
  `kPaperConvergenceColor`), mapped when painted
  (`SchematicPalette::ink()`); `TraceStore` refusing near-black and
  near-white trace colors keeps traces distinct from both in either
  palette. New schematic colors go in `SchematicPalette`, never as a
  constant in the drawing code. `tests/ThemeTest.cpp`.
- **`ViewOptions`** — global (static) drawing options: instance label
  (name / model under the box / both), `sinkRows`, `maxSinks`,
  `groupBy`. Read by `EquipotentialView` while building shapes, so they
  reach every export. `tests/FanoutTest.cpp`.
- **`AppFont`** — the default font (`addAppFont()`, loaded first by
  `setupFonts()`; the tests use it too): DroidSans with `SymbolFont.h`
  merged in, a subset of DejaVu Sans holding the symbols DroidSans lacks
  (arrows, math operators, geometric shapes, ...; how to regenerate it is
  in its header). A label character with no glyph in either draws ImGui's
  replacement glyph in the PNG export and on screen: add its block to the
  subset rather than a font per script. `tests/SvgExportTest.cpp`
  (`EveryCharacterDrawnHasAGlyph`) checks the labels of an export.
- **`RasterPainter`** / **`PngWriter`** — the PNG export: the painter
  records the drawing S times larger into an `ImDrawList` (geometric AA,
  text baked by the dynamic font atlas at the scaled size; it must call
  `_SetPixelDensity()` or this ImGui culls every stroke), then fills its
  triangles in software over white; `PngWriter` encodes RGB with its own
  deflate (fixed Huffman + LZ77, no zlib). `HeadlessView` acts as a
  texture-capable backend (`ImGuiBackendFlags_RendererHasTextures`,
  `serviceTextures()`), so headless text is measured at exact sizes like
  the GUI. `tests/RasterTest.cpp` (with a small inflate).
- **`SchematicPainter`** — what `SchematicView` draws with: the subset of
  `ImDrawList` it uses, same names and argument order, plus
  `AddTextVertical()` (text turned a quarter turn counterclockwise, by its
  box's top-left corner: `addTextVertical()` renders it level through
  `ImFont::RenderText` and turns the vertices; SVG, `rotate(-90 x y)`).
  `ImDrawListPainter` paints on screen. `SvgPainter` (`SvgPainter.cpp`)
  writes the same drawing as SVG, keeping text as `<text>` pinned to the
  ImGui-measured width (`textLength`). `SchematicView::exportSvg()` draws a
  copy of the view at 1x over the whole sheet, with `exporting` set to leave
  out hover, pending pins and the hierarchy toggle; the selected instance or
  net is kept (same outline/halo as on screen). At 1x no
  label or pin fades out. **File > Export Schematic as SVG...** saves it
  (native: `NativeFileDialog::saveFile()`; WASM: a Blob download,
  `najaDownloadText` in `AppLogic.cpp`). `render()` draws only the boxes,
  frames and wire trees that reach the canvas (widened by `kNameMaxW` for
  names, a few pixels for halos and badges; port flags and labeled wires
  always), so an export, whose sheet holds everything, draws it all; a
  new mark reaching further from its shape than that must widen the test.
  A curved gate body has fewer points the smaller it's drawn
  (`curveSegments()`: all of them at 1x and closer, so exports are
  unchanged); filling it is ImGui's concave triangulation, per point.
  New drawing code goes through
  the painter, never straight to an `ImDrawList`, or it won't reach exports.
  `BeginGroup()`/`EndGroup()` give the SVG its structure (no-ops for the
  other painters): `SchematicView::render()` wraps each route/net
  (`netGroup()`: `class="net"`, `data-net`, `data-driver` "path:pin" or a
  port name, `data-driver-id-path`, `data-label`, `data-partial`), box
  (`instanceGroup()`: `class="instance"`, `data-path`, `data-id-path`,
  `data-model`), port flag (`class="port"`, `data-name`,
  `data-direction`), summary (`class="summary"`, `data-group`,
  `data-count`) and module frame (`class="module"`), plus
  `data-path-json`/`data-driver-json` when a name is empty or holds `/` or
  `:`. Groups and decorations must not change the drawing:
  `tests/SvgExportTest.cpp` compares an undecorated export, group tags
  stripped, to `tests/data/export_golden.svg` (rewrite it with
  `NAJA_SCHEMATIC_UPDATE_GOLDEN=1` only for a deliberate drawing change).
  The decorated page (`layoutPage()`/`paintPage()`) is shared by
  `exportSvg()` and `exportPng()`.
- **`SchematicInteraction`** — the pure side of the schematic's pin
  interactions: `pickPin()` (nearest-pin hit test, radius capped in world
  units so a pin doesn't swallow box-body clicks at low zoom) and
  `PendingRequests` (in-flight pin requests, which expire after 5 s).
  `tests/SchematicInteractionTest.cpp` tests them. The click flow itself is
  covered end to end by `tests/EquipotentialViewTest.cpp`. That test drives
  the real `EquipotentialView::renderSchematic()` in a headless ImGui context
  with no render backend: it moves the mouse and clicks through the ImGui IO
  API, then asserts on what `FakeNetlistProvider` received and on the
  geometry, read through `EquipotentialView::schematicForTesting()`. Use the
  same pattern for new canvas interactions.

### Diagnosis overlay

Once `DiagnosisStore` holds data, three places render it — no polling, they
just query the store each frame:
- `NetlistTree` (`NetlistTreeInstanceNode::getColor()`/`getDiagnostics()`) —
  colors the tree label and shows a hover tooltip for a flagged instance.
- `EquipotentialView`/`SchematicView` — tints a flagged instance's box
  outline (`InstanceShape::diagOutline`), a flagged pin's dot
  (`Port::color`), and a wire whose endpoint pin is flagged (`NetWire::color`
  inherits the pin's color); hovering an instance box shows the same tooltip
  as the tree.
- `DiagnosisView` — the flat list, independent of what's currently expanded/
  loaded in the tree or schematic.

Path matching convention: `NetlistTreeInstanceNode::getInstancePath()`
and `InstanceShape::path` are the same `InstancePath` (ids + names,
compared by id). A `DiagnosisItem` matches it by `idPath` when it has one,
else by its name `path` (see `DiagnosisStore::findInstanceItems()`).
`get_properties`, `instance_selected` and `resolve_instance` send the path
as `path` + `id_path`, and `expand_instance_terms`
tags its request with it as `instance_path` + `instance_id_path` (echoed
back in the reply, so the view knows which box it's for -- two anonymous
sibling boxes differ only by id).

### User controls documentation

Every user-facing control -- keyboard shortcut, bare canvas key, mouse
action -- is documented in **two places that must be kept up to date with
the code in the same change**: the in-app **Help > Keyboard Shortcuts**
window (`renderShortcutsWindow()` in `AppLogic.cpp`) and the "Controls"
section of the top `README.md` (`python/README.md` only links to it). When
adding, removing or changing a control, update both. The code they
describe: `handleShortcuts()` (global Ctrl/Cmd chords, labeled in the
View menu with `NAJA_SHORTCUT()`, Cmd on native macOS since ImGui maps
`ImGuiMod_Ctrl` to Cmd there), `SchematicView::handleInteraction()` (bare
canvas keys, ignored while Ctrl/Cmd/Alt is held, and wheel/drag), and the
canvas clicks in `EquipotentialView::renderSchematic()`. Dragging with any
button pans, so canvas clicks and the context menu act on release, and only
when the mouse wasn't dragged (`mouseDragged()`).

### VSCode extension (`vscode/`)

The viewer in an editor tab: plain JavaScript, no build step
(npm packages only for tests and packaging).
`src/view.js` holds one webview panel and one `naja-schematic --stdio` process
(`src/backend.js`) and relays messages between them; `media/webview.js` is the
page (`Module.najaSend`/`deliverMessage`, as `widget.js`). The viewer bundle is
**not** in the extension: it's read from the Python package that answers it
(`_bundle.bundle_path()`), so viewer and protocol always match.
The package is always the latest release, in the extension's own venv
(`src/package.js`: made on the first use, upgraded with pip when a schematic is
opened with none open, at most hourly; the installed one when offline), never one
found in the user's environments; only `najaSchematic.pythonPath` overrides
it, and is never upgraded.
`src/design.js` turns the `najaSchematic.*` settings into the CLI's arguments:
keep it in step with `add_design_arguments()`. A `.v` file alone is RTL when it has
anything naja's gate-level reader can't read (`src/verilog.js`: its scanner's
vocabulary; extend both together). `src/failure.js` turns the process's last
exception into what the panel says (missing modules by name, and what to do);
it reads naja's own messages, which `test/backend.test.js` checks. A reload is a new process and a
new page; every message carries its `run`, so one from before is dropped. The
page keeps the viewer's Ctrl chords (Ctrl on macOS too, as in any browser
build) from VSCode's keybindings: update
`viewerChords` when `handleShortcuts()` gains one. Sources open in VSCode's
editor: the page sets `Module.najaHostEditor`, so the viewer has no Source tab
and its entry reads "Go to Source" (`SourceStore::hostEditor()`,
`menuLabel()`: use it for any such entry); `src/sources.js` takes the
`sources_response` it relays, asks for each file (`load_source`) and
`src/editor.js` opens them, and back: Show in / Add to Schematic on an editor's
lines (`showInSchematic()`) asks each open view, the last used first
(`SchematicView.find()`: a `find_source` of the extension's own, whose reply
goes on to the viewer, which draws it, unless it's empty: VSCode says so). With `--stdio`,
`load_design()` writes no diagnostics files (it runs in the user's workspace).
`src/waveforms.js` links a schematic to a VCD open in VaporView (Link Waveforms to
Schematic), through that extension's public API only: it's GPL-3.0, so copy or
bundle nothing of it, its types package included. The marker's time puts every
signal's value on the schematic (`signal_values_response` by net, sent by the
extension, not the Python process), a wire selected there is revealed in the
waveforms. `src/vcd.js` reads the signals' names from the file's header (that API
can't list them), names them as naja does (`netOf()`, kept in step with
`demo/waves/vcd.js`: `test/vcd.test.js` compares the two) and finds the design's
scope by its top's ports and instances.
`README.md` is the Marketplace page: for users only, its images by absolute URL.
Tests (`vscode/DEVELOPMENT.md`): `node --test` units, and suites in
real VSCode windows on the files the `.vsix` holds (`test/integration/`:
opening/reloading, mouse and keys through Playwright, going to sources, installing the package,
the Python extension's interpreter), all run by `.github/workflows/vscode.yml`
on Linux, macOS and Windows and on the oldest VSCode `engines` allows. pip
there reads a local wheel folder, so najaeda is downloaded once per runner,
and cached.

### VSCode workspace settings

`.vscode/settings.json` locks `cmake-tools` to preset mode
(`native-debug`), pointing IntelliSense at
`../naja-schematic-build/native-debug/compile_commands.json`.

### No third-party names

Never name another EDA tool, vendor, product or customer library -- in
code, comments, tests, test data, docs, commit messages, PR titles and
bodies, or issue comments. Describe a convention generically ("as
schematic tools usually draw it", "primitives defined in Python"), not by
whom else does it. A reply to the user in chat may name tools; anything
written to the repo or to GitHub may not. Interface names that already
exist and are real APIs (najaeda's `primitives.xilinx`, the `--xilinx`
flag) stay as they are, but don't add prose around them. Two exceptions:
Surfer, the open-source waveform viewer the live demo embeds (`demo/waves/`),
may be named where the demo uses it, credits it or states its license. So may
VaporView, the waveform viewer extension the VSCode extension links to.

### Protected main

`main` is protected by a repository ruleset ("Protect main"): no
force-push or deletion, changes through a pull request (no approval
needed), and these checks must pass, matched by job name: `coverage`,
`build-and-test` (Emscripten), `native-linux`, `native-macos`, `lint`
(REUSE), `live-demo` (Pages). Renaming one of those jobs blocks every PR
until the ruleset is updated too. So must the benchmarks: the `codspeed`
and `codspeed-host` jobs, which run them, and `CodSpeed Performance
Analysis`, posted by CodSpeed's app, which fails on a regression. The
Python package's checks aren't
required: they only run when its inputs change. Repository admins may
bypass.

### Licensing (REUSE)

Files carry no license headers: `REUSE.toml` lists every file by path
(explicitly, not `**`, so third-party exceptions aren't double-annotated),
and `.github/workflows/reuse.yml` runs `reuse lint`. **Add every new
file to the right `[[annotations]]` list in the same change**, or CI fails
with "no copyright and licensing information". Check locally with
`pip install "reuse[charset-normalizer]" && reuse lint`.
