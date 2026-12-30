# Naja Schematic for VSCode

Browse Verilog, SystemVerilog and VHDL designs as interactive schematics, in
an editor tab. This is a preview.

- **Open Schematic**: right-click a `.v`, `.v.gz`, `.sv`, `.vhd`, `.vhdl` or `.f` (file
  list) in the Explorer, or use the button in its editor's title. Several
  selected files are loaded as one design.
- **Naja: Open Configured Design**: loads the files named in the
  `najaSchematic.files` setting.
- **Go to Source**: right-click a box, a wire or a row of the tree to open where
  it's written in an editor beside the schematic. When there are several places
  (an instance and its module's definition, a gate and the RTL it comes from),
  VSCode asks which.
- **Show in Schematic**: right-click a line, or a selection, of the design's
  source while its schematic is open. The operators, registers, instances or
  declared nets it became are drawn in place of what the schematic shows; **Add to
  Schematic** keeps that and highlights them in it.
- **Reload** (the schematic tab's title): loads the design again from the saved
  files and the current settings.
- **Naja: Show Log**: what naja said while loading.

The viewer's own controls are listed in its Help > Keyboard Shortcuts. They use
Ctrl on macOS too; Cmd shortcuts are VSCode's.

## Requirements

The design is loaded by the
[`naja-schematic`](https://pypi.org/project/naja-schematic/) Python package
(Python 3.10 or later). The extension offers to install it from PyPI in an
environment of its own, made with the interpreter selected in the Python
extension, else `python3`, and keeps it at the latest release: it looks for a new
one when a schematic is opened with no other open, at most once an hour.
Offline, the installed one is used.

To use another environment instead, set `najaSchematic.pythonPath`. It's used as
it is, and upgrading it is up to you.

With a remote (SSH, containers, WSL), all of this happens on the remote machine.

## Settings

Paths are relative to the workspace folder. For a gate-level netlist:

```json
{
  "najaSchematic.files": ["build/netlist.v"],
  "najaSchematic.liberty": ["lib/cells.lib"]
}
```

For RTL:

```json
{
  "najaSchematic.files": ["rtl/design.f"],
  "najaSchematic.top": "my_top",
  "najaSchematic.defines": ["SYNTHESIS"]
}
```

For VHDL, `najaSchematic.generics` sets generics of the top entity, e.g.
`["WIDTH=16", "RESET_ACTIVE=true"]`.

With `"najaSchematic.yosysSrc": true`, Go to Source leads from a Yosys netlist's
gates to their RTL, and Show in Schematic from the RTL to the gates; list the directories its relative paths start from in
`najaSchematic.sourceRoots`.

One `.v` file alone is read as RTL if it has anything a gate-level netlist
doesn't (operators, `always`, directives, ...), else as a netlist; set
`najaSchematic.verilog` to `"rtl"` or `"netlist"` to choose. RTL needs all its
modules: select their files together, or name them in a `.f` file. Relative paths in a `.f` file
start at the workspace folder (`najaSchematic.workingDirectory`).

## Development

There is nothing to build: plain JavaScript, with npm packages only for tests
and packaging. The viewer bundle comes from the Python package, so the two always
match. To run a checkout's own Python side and viewer, set
`PYTHONPATH=<repo>/python` and `NAJA_SCHEMATIC_BUNDLE=<bundle>` (built with
`-DNAJA_SCHEMATIC_WASM_MODULE=ON`) in the environment VSCode is started from.

```bash
npm ci
export NAJA_SCHEMATIC_TEST_PYTHON=/path/to/venv/bin/python   # with the package installed
npm test                             # arguments, process handling, each kind of design
npm run test:integration             # in real VSCode windows
npm run test:integration -- controls # one suite of test/integration/suites
npm run package                      # the .vsix
```

`test/integration/run.js` says what else it reads from the environment.
