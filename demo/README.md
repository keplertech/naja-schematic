# Live demo

A static site where the viewer, built with naja linked in, loads and
explores a design entirely in the browser, a gate-level netlist,
SystemVerilog or VHDL RTL: no server, no host.
`.github/workflows/pages.yml` builds it and publishes it to GitHub Pages
from `main`.

- `index.html`: the landing page, listing the designs: each card says
  whether naja reads it as a netlist or elaborates it from RTL (its newer,
  less mature frontends; a note under the title says what that means) and
  links to its source (`kind`, `source` in `demo.js`).
- `demo.js`: the designs, and the one the viewer page loads
  (`viewer.html?design=<id>`). Run before the viewer's script, it sets
  `Module.najaFiles` (the files to fetch: path in the viewer's file system
  -> URL), `Module.najaDesign` (how to load them, and `trace`: the pins
  whose fan-in cones the viewer draws first) and `Module.najaLayout` (the
  panel split), and says in the page's footer what the first view shows.
  Each design opens on a start trace: a cone of a few dozen nets across a
  few modules reads well in a browser window, the top sheet of a real
  design doesn't.
- `tour.js`: the viewer page's guided tour, run after `demo.js`: a card
  over the schematic, one step at a time (what's drawn, moving around,
  following a net, tracing, opening a module, sources), opened by itself
  on a first visit once the design is drawn (`localStorage` remembers it;
  the footer's Tour button and `?tour=1` reopen it). It only explains: the
  canvas can't be pointed into from the page. On a touch-only device the
  viewer can't be used (wheel zoom, right-click menus): the page says so,
  points at the video on the landing page, and fetches the viewer's wasm
  only if the reader goes on anyway (`Module.instantiateWasm`).
- `assemble_site.py [--cache DIR] BUILD_DIR SITE_DIR`: assembles the site
  from a WASM build configured with `-DNAJA_SCHEMATIC_WASM_NAJA=ON`,
  fetching the RTL designs `designs.toml` pins (see below; `--cache`
  keeps them by hash, so a rebuild needs no network). The site carries
  the designs' notices: `designs/NOTICE.txt`, written from `REUSE.toml`
  for the files kept here and from `designs.toml` for the fetched ones,
  and the license texts it names, and the README's video
  (`docs/demo.gif`), shown on the landing page.
- `check_site.py SITE_DIR`: fails unless every design has its notice and
  loads in headless Chrome with its expected top, its start trace drawn,
  its tour stepped through to the end and no console error, and unless a
  phone gets the notice, no wasm until it goes on, and then the design.
- `designs.toml`: the RTL designs, which are not stored here: each one's
  upstream repository, the commit, and every file the site serves, at its
  path there, with its SHA-256 (a file that differs fails the build),
  grouped by copyright holders and license; and the license texts they
  need that nothing kept here uses (from SPDX's license list).
  `assemble_site.py` fetches them into the site's `designs/<name>/`.
  `.github/workflows/pages.yml` caches them, keyed on this file.
  Its `[surfer]` table pins the waveform viewer's web build the same way:
  it's in the published site (`waves/surfer/`, with its notice and
  license), never in this repository.
- `waves/`: the page a design with `waves` (SERV) opens instead of
  `viewer.html`: the schematic over the waveforms of a simulation,
  [Surfer](https://surfer-project.org/) in its own frame. `waves.js` links
  the two (the cursor's time puts each net's value on the schematic, a
  clicked wire shows its waveform), `vcd.js` reads the trace, and
  `surfer.html` and `bridge.js` drive Surfer.
- `vscode-serv/`: SERV as a folder to open in VSCode, its schematic linked to its
  waveforms in VaporView (`vscode/README.md` links to it): the settings, the
  signals first shown (`hello.json`, a VaporView session) and a README.
  `assemble_site.py` adds SERV's RTL, its trace, its testbench and the notices, and
  the site serves it as `serv-vscode.zip`. To make only that:
  `python3 demo/assemble_site.py --vscode-sample serv-vscode.zip`.
- `designs/`: what the site serves that is kept here: the gate-level
  netlist and its cell library, gzip-compressed (naja reads them as they
  are), and `ibex/ibex.f`, the file list slang reads for Ibex
  (`+define+SYNTHESIS`, include directories, the sources), naming its
  fetched files where `demo.js` puts them in the viewer's file system
  (`/demo/ibex/...`), and `cvfpu/cvfpu.f`, FPnew's, naming the files of
  two fetched designs (`/demo/cvfpu/...`, `/demo/common_cells/...`).
  Microwatt's VHDL needs no file list: `demo.js`
  names its sources one by one (naja finds the units across them, in any
  order). `serv/` holds SERV's file list, its simulation trace
  (`hello.vcd.gz`) and the testbench that made it (`hello_tb.v`).

To try it locally:

```bash
emcmake cmake -S . -B ../naja-schematic-build/wasm-naja -G Ninja \
  -DCMAKE_BUILD_TYPE=Release -DNAJA_SCHEMATIC_WASM_NAJA=ON \
  -DBoost_INCLUDE_DIR=/path/to/boost_1_89_0
cmake --build ../naja-schematic-build/wasm-naja
python3 demo/assemble_site.py --cache ../naja-schematic-build/design-cache \
  ../naja-schematic-build/wasm-naja ../naja-schematic-build/site
python3 -m http.server -d ../naja-schematic-build/site 8080
```

## The designs

Four open-source cores, three RISC-V and one POWER, and a floating-point
datapath.

**tinyRocket** (`tinyrocket.v.gz`, top `RocketTile`, ~20,300 cells;
BSD-3-Clause (Berkeley) and Apache-2.0 (SiFive)): a gate-level netlist,
synthesized from its RTL to the SkyWater 130 nm high-density standard
cells (`sky130_fd_sc_hd__tt_025C_1v80`, Apache-2.0) with an open-source
synthesis flow: flattened logic within each module, the hierarchy kept,
constants tied by `conb_1` cells. Memories are kept as modules with ports
and no contents.

**Ibex** (`ibex/`, top `ibex_top`): SystemVerilog RTL from
[lowRISC/ibex](https://github.com/lowRISC/ibex) at `743aa1ac`, unchanged:
the files `ibex_top` needs in its default configuration (the core, the
`prim` library it uses, two stream cells) and the headers they include,
with the project's `LICENSE` and `NOTICE`. Apache-2.0 (lowRISC
contributors, ETH Zurich and University of Bologna, Microsoft), the two
stream cells SHL-0.51 (ETH Zurich and University of Bologna). naja
elaborates it in the page (slang), in about three seconds.

**Microwatt** (`microwatt/`, top `core`, ~100,000 cells): VHDL RTL from
[antonblanchard/microwatt](https://github.com/antonblanchard/microwatt) at
`0a93a05`, unchanged: the files the `core` entity needs, with the
project's `LICENSE` (CC-BY-4.0, IBM). The core is loaded with its
generics' defaults (FPU and branch target cache on, not the simulation
build), with no SoC or FPGA wrapper around it. naja elaborates it in the
page, in about fifteen seconds; its registers are word-level flip-flops,
as wide as the VHDL signal or record they hold.

**FPnew FMA** (`cvfpu/` and `common_cells/`, top `fpnew_fma`):
SystemVerilog RTL from
[pulp-platform/cvfpu](https://github.com/pulp-platform/cvfpu) at
`841b19b`, unchanged: the fused multiply-add unit with the files it
needs, and the package, leading-zero counter and headers it uses from
[pulp-platform/common_cells](https://github.com/pulp-platform/common_cells)
at `1281545` (v1.40.0), with each project's license. SHL-0.51 (ETH Zurich
and University of Bologna), one header Apache-2.0 (lowRISC contributors).
The unit is loaded with its parameters' defaults: single precision and no
pipeline registers, so it is one combinational cone, whose operators
(comparators, multiplexers, a 48-bit multiplier, adders, shifters) are
anonymous: its start trace names its pin by instance id, and
`check_site.py` checks that cone still holds the multiplier and the
adder. naja elaborates it in the page in well under a second.

**SERV** (`serv/`, top `serv_rf_top`): Verilog RTL from
[olofk/serv](https://github.com/olofk/serv) at `f200eb2`, unchanged: the
bit-serial RISC-V core with its register file, and the project's
`LICENSE`. ISC (Olof Kindgren), one file Apache-2.0 (lowRISC contributors,
ETH Zurich and University of Bologna). It opens on its top sheet beside
its waveforms.

To update a fetched design, change its commit in `designs.toml` and each
file's SHA-256 (and the list, if the design needs other files: then
`ibex.f` or `demo.js` too), and check its start trace still draws its
cone. `REUSE.toml` records the copyright holders and license of each file
kept here, `designs.toml` those of each fetched one.
