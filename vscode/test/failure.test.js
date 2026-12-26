// The messages are naja's own; backend.test.js checks it still says them.
"use strict";

const assert = require("node:assert/strict");
const test = require("node:test");
const { explainFailure } = require("../src/failure");

const TRACEBACK = ["Traceback (most recent call last):", '  File "server.py", line 1, in main',
                   "    load_design(args)", "    ~~~~^^^^^^"];

test("modules RTL lacks are named once, with what to do", () => {
  const { text, detail } = explainFailure([...TRACEBACK,
    "naja.SystemVerilogSyntaxError: Error while parsing SystemVerilog: SystemVerilog compilation failed:",
    "core.v:243:5: error: unknown module 'SRAM128'", "    SRAM128 u_sram (", "    ^~~~~~~",
    "core.v:250:5: error: unknown module 'SRAM128'", "core.v:260:5: error: unknown module 'PLL'", "",
  ], ["--systemverilog", "core.v"]);
  assert.match(text, /: SRAM128, PLL aren't defined\. Select all the design's files/);
  assert.match(detail, /^Error while parsing SystemVerilog/);
  assert.doesNotMatch(detail, /Traceback|\^\^|naja\.System/);
});

test("a netlist's missing cell asks for Liberty files", () => {
  const { text } = explainFailure([...TRACEBACK,
    "RuntimeError: Error while parsing Verilog at gl.v:2:10: In gl.v at line 2, column 10: " +
    "INVX1 cannot be found in SNL while constructing instance u"], ["--verilog", "gl.v"]);
  assert.match(text, /: INVX1 isn't defined\. .*najaSchematic\.liberty/);
});

test("a missing VHDL entity", () => {
  const { text } = explainFailure([
    "RuntimeError: Naja NL error: VHDL constructor: missing entity: leaf in 'm.vhd' at line 3, column 32"],
    ["--vhdl", "m.vhd"]);
  assert.match(text, /: leaf isn't defined\. Select all/);
  assert.doesNotMatch(text, /allowUnknownDesigns/);  // not for VHDL
});

test("a testbench is hinted at, other errors are given as they are", () => {
  assert.match(explainFailure(["naja.SystemVerilogUnsupportedError: Unsupported (1):", " - tb.v:21:17: x"],
    ["--systemverilog", "tb.v"]).text, /testbench/);
  const { text, detail } = explainFailure(["RuntimeError: Liberty file `no.lib` does not exist."],
    ["--verilog", "a.v"]);
  assert.equal(text, "The design couldn't be loaded.");
  assert.equal(detail, "Liberty file `no.lib` does not exist.");
});

test("a long error is cut, and no error gives nothing", () => {
  const many = Array.from({ length: 30 }, (_, i) => `line ${i}`);
  assert.match(explainFailure(["ValueError: x", ...many], []).detail, /line 10\n\(19 more lines in the log\)$/);
  assert.equal(explainFailure(["loading", "Killed"], []), null);
});
