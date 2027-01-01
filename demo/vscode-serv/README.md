# SERV: schematic and waveforms in VSCode

[SERV](https://github.com/olofk/serv), a bit-serial RISC-V core, with the
waveforms of a program that prints "Hi" on a serial line.

1. Trust this folder when VSCode asks, and install the two extensions VSCode recommends for this folder:
   [Naja Schematic](https://marketplace.visualstudio.com/items?itemName=keplertech.naja-schematic)
   and [VaporView](https://marketplace.visualstudio.com/items?itemName=lramseyer.vaporview).
2. In the command palette, run **Naja: Open Configured Design**. The first time,
   accept the installation of the `naja-schematic` Python package (Python 3.10 or
   later).
3. Right-click `hello.vcd` in the Explorer and choose **Link Waveforms to
   Schematic**.

Then:

- Click in the waveforms to place the marker: every wire of the schematic shows
  its value at that time. Zoom in on the schematic with the wheel if they're too
  small to read.
- Click a wire in the schematic: its signal is shown in the waveforms.
- Click the **+** on `cpu` to open the core and see the values inside.

`hello_tb.uart_tx` is the serial line: "H" starts at 4965 ns, "i" at 36325 ns.

## Files

- `rtl/`: SERV's RTL, unchanged, and its `LICENSE`.
- `serv.f`: the files the schematic is loaded from.
- `hello.vcd`: the waveforms; `hello_tb.v`: the testbench that made them.
- `hello.json`: the signals VaporView shows first.
- `NOTICE.txt`, `LICENSES/`: the copyright holders and licenses of these files.
