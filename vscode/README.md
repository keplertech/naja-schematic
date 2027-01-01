# Naja Schematic for VSCode

See your Verilog, SystemVerilog or VHDL as an interactive schematic, next to
the code: RTL or gate-level netlists, from one file to a whole processor core.
Follow a signal across the hierarchy, and go from a line to its logic and back.

![Lines of a RISC-V core's ALU selected in the editor and shown as a schematic, a signal traced to its driver across the hierarchy, then the source of a gate opened](https://raw.githubusercontent.com/keplertech/naja-schematic/main/docs/vscode.gif)

*[Ibex](https://github.com/lowRISC/ibex), an open-source RISC-V core.* To try the
viewer without installing anything, open the
[live demo](https://keplertech.github.io/naja-schematic/).

## Quick start

1. Install the extension. It needs Python 3.10 or later.
2. Right-click a design file in the Explorer and choose **Open Schematic**. For
   RTL in several files, select them together or open their `.f` file list.
3. The first time, accept the installation of the `naja-schematic` Python
   package. It goes in an environment of the extension's own.

Then click a pin to follow its net, or right-click it to trace it to its driver.

The extension is a preview:
[tell us](https://github.com/keplertech/naja-schematic/issues) what doesn't work
on your design.

## Features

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
- **Link Waveforms to Schematic**: right-click a `.vcd` file while the schematic
  of its design is open, to see its values on the wires ([Waveforms](#waveforms)).
- **Reload** (the schematic tab's title): loads the design again from the saved
  files and the current settings.
- **Naja: Show Log**: what naja said while loading.

The viewer's own controls are listed in its Help > Keyboard Shortcuts. They use
Ctrl on macOS too; Cmd shortcuts are VSCode's.

## Waveforms

A schematic can be linked to the waveforms of its design's simulation, shown by
the [VaporView](https://marketplace.visualstudio.com/items?itemName=lramseyer.vaporview)
extension (to install too):

1. Open the schematic of the design simulated.
2. Right-click the simulation's `.vcd` file in the Explorer and choose **Link
   Waveforms to Schematic**. VSCode asks where the design is in the trace when its
   ports and instances don't tell.

![A trace linked to the schematic of a RISC-V core: the values on its wires change with the waveforms' marker, then a wire clicked shows its waveform](https://raw.githubusercontent.com/keplertech/naja-schematic/main/docs/vscode-waveforms.gif)

Place the marker in the waveforms, and every wire shows its value at that time.
Click a wire, and its signal is shown in the waveforms. Right-click one with a value
of several bits for **Show Value As**: the format is kept for the workspace.

To try it, download
[SERV with its waveforms](https://keplertech.github.io/naja-schematic/serv-vscode.zip),
a small RISC-V core printing "Hi", unzip it and open its `serv-vscode` folder in
VSCode: its README says what to do.

Only uncompressed VCD files can be linked for now, and values follow the marker when
it's released, not while it's dragged.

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
