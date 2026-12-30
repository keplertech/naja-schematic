"use strict";

const assert = require("node:assert/strict");
const path = require("node:path");
const test = require("node:test");
const { designArguments, resolvePath } = require("../src/design");

// Absolute paths as this platform writes them.
const abs = (file) => path.resolve(file);
const args = (files, settings = {}) => designArguments(files, settings, "/w");

test("one .v file is a netlist, with its Liberty files first", () => {
  assert.deepEqual(args([abs("/w/a.v")], { liberty: ["c.lib", abs("/l/d.lib")], yosysSrc: true }),
    ["--liberty", abs("/w/c.lib"), abs("/l/d.lib"), "--verilog", abs("/w/a.v"), "--yosys-src"]);
});

test("a compressed netlist is a netlist", () => {
  assert.deepEqual(args([abs("/w/a.v.gz")]), ["--verilog", abs("/w/a.v.gz")]);
});

test("a netlist takes no top or define, which the server refuses", () => {
  assert.deepEqual(args([abs("/w/a.v")], { top: "t", defines: ["X"] }), ["--verilog", abs("/w/a.v")]);
});

test("several .v files, .v with .sv, and .v set to rtl are SystemVerilog", () => {
  assert.deepEqual(args([abs("/w/a.v"), abs("/w/b.v")]), ["--systemverilog", abs("/w/a.v"), abs("/w/b.v")]);
  assert.deepEqual(args([abs("/w/a.v"), abs("/w/b.sv")]), ["--systemverilog", abs("/w/a.v"), abs("/w/b.sv")]);
  assert.deepEqual(args([abs("/w/a.v")], { verilog: "rtl", top: "t", defines: ["X", "Y=1"] }),
    ["--systemverilog", abs("/w/a.v"), "--define=X", "--define=Y=1", "--top=t"]);
});

test("a file list, alone or with sources", () => {
  assert.deepEqual(args([abs("/w/a.f")]), ["--flist", abs("/w/a.f")]);
  assert.deepEqual(args([abs("/w/a.f"), abs("/w/b.v")]), ["--systemverilog", abs("/w/b.v"), "--flist", abs("/w/a.f")]);
});

test("VHDL files", () => {
  assert.deepEqual(args([abs("/w/a.vhd"), abs("/w/b.VHDL")], { top: "t", allowUnknownDesigns: true }),
    ["--vhdl", abs("/w/a.vhd"), abs("/w/b.VHDL"), "--top=t", "--allow-unknown-designs"]);
});

test("generics are VHDL's only", () => {
  const generics = ["WIDTH=16", "TITLE=two words"];
  assert.deepEqual(args([abs("/w/a.vhd")], { generics }),
    ["--vhdl", abs("/w/a.vhd"), "--generic=WIDTH=16", "--generic=TITLE=two words"]);
  assert.deepEqual(args([abs("/w/a.sv")], { generics }), ["--systemverilog", abs("/w/a.sv")]);
});

test("extra arguments come last", () => {
  assert.deepEqual(args([abs("/w/a.sv")], { allowUnknownDesigns: true, sourceRoots: ["rtl"],
                                       extraArgs: ["--max-sinks", "8"] }),
    ["--systemverilog", abs("/w/a.sv"), "--allow-unknown-designs", "--source-root", abs("/w/rtl"),
     "--max-sinks", "8"]);
});

test("files that aren't one design are refused", () => {
  assert.throws(() => args([]), /No design file/);
  assert.throws(() => args([abs("/w/a.txt")]), /Not a design file/);
  assert.throws(() => args([abs("/w/a.f"), abs("/w/b.f")]), /Only one/);
  assert.throws(() => args([abs("/w/a.v"), abs("/w/b.vhd")]), /together/);
  assert.throws(() => args([abs("/w/a.v"), abs("/w/b.v")], { verilog: "netlist" }), /Only one/);
});

test("paths are relative to the workspace folder", () => {
  assert.equal(resolvePath("${workspaceFolder}/x", "/w"), abs("/w/x"));
  assert.equal(resolvePath("../x", abs("/w/d")), abs("/w/x"));
});
