// The process side. The tests running naja need an interpreter with the
// naja-schematic package: $NAJA_SCHEMATIC_TEST_PYTHON (skipped without).
"use strict";

const assert = require("node:assert/strict");
const fs = require("node:fs");
const os = require("node:os");
const path = require("node:path");
const test = require("node:test");
const { designArguments } = require("../src/design");
const { explainFailure } = require("../src/failure");
const { Backend, findBackend, lineSplitter, probe } = require("../src/backend");

const python = process.env.NAJA_SCHEMATIC_TEST_PYTHON;
const needsNaja = { skip: python ? false : "no NAJA_SCHEMATIC_TEST_PYTHON", timeout: 60000 };
const data = path.join(__dirname, "../../tests/data");

test("lines are put together across chunks, inside a character too", () => {
  const lines = [];
  const split = lineSplitter((line) => lines.push(line));
  const bytes = Buffer.from("é1\r\n\n2\u20283\nrest");
  for (const byte of bytes) split(Buffer.from([byte]));
  assert.deepEqual(lines, ["é1", "", "2\u20283"]);
});

test("an interpreter that doesn't run isn't a backend", async () => {
  assert.equal(await probe("/nowhere/python"), null);
  assert.equal(await findBackend([null, "/nowhere/python"]), null);
});

test("an interpreter that doesn't run is reported once", async () => {
  const exits = [];
  await new Promise((resolve) => new Backend("/nowhere/python", [], __dirname, {
    message() {}, log() {}, exit: (how) => { exits.push(how); setTimeout(resolve, 100); },
  }));
  assert.equal(exits.length, 1);
  assert.match(exits[0], /ENOENT/);
});

// Every kind of design, with the arguments the settings give: they're ones
// the package's command line takes.
const designs = {
  SystemVerilog: [["sv/two_tops.sv"], { top: "second", defines: ["A", "B=1"] }],
  "a file list": [["flist"], {}],
  "RTL in a .v file": [["constants/top.v"], {}],
  "a netlist with Liberty": [["gate_polarity/top.v"], { liberty: ["gate_polarity/cells.lib"] }],
  "a netlist with unknown cells": [["unknown_cells/design.v"],
    { allowUnknownDesigns: true, yosysSrc: true, sourceRoots: ["sources"],
      extraArgs: ["--max-sinks", "8"] }],
  VHDL: [["vhdl/top.vhd", "vhdl/leaf.vhd"], {}],
  "VHDL with generics": [["vhdl/generics.vhd"], { top: "generics", generics: ["WIDTH=4", "title=two words"] }],
};
for (const [kind, [names, settings]] of Object.entries(designs)) {
  test(`${kind} is loaded and answers`, needsNaja, async (t) => {
    let files = names.map((name) => path.join(data, name));
    if (names[0] === "flist") {
      const directory = fs.mkdtempSync(path.join(os.tmpdir(), "njs-"));
      t.after(() => fs.rmSync(directory, { recursive: true }));
      files = [path.join(directory, "design.f")];
      fs.writeFileSync(files[0], "sv/operators.sv\n");  // from the working directory
    }
    const log = [];
    const root = await new Promise((resolve, reject) => {
      const backend = new Backend(python, designArguments(files, settings, data), data, {
        message: (json) => { backend.stop(); resolve(JSON.parse(json)); },
        log: (line) => log.push(line),
        exit: (how) => reject(new Error(`${how}\n${log.join("\n")}`)),
      });
      backend.send('{"request":"load_root"}');
    });
    assert.equal(root.response, "root_response");
  });
}

test("a design that doesn't load ends the process, saying why", needsNaja, async () => {
  const lines = [];
  const how = await new Promise((resolve) => new Backend(python, ["--verilog", "/nowhere.v"],
    __dirname, { message() {}, log: (line) => lines.push(line), exit: resolve }));
  assert.equal(how, "exit code 1");
  assert.match(lines.join("\n"), /nowhere\.v/);
});

// What explainFailure() reads is what naja says today.
const incomplete = {
  "RTL": ["top.v", "module top(input a, output y); wire n = ~a; missing u(n, y); endmodule\n"],
  "a netlist": ["top.v", "module top(a, y); input a; output y; missing u(.A(a), .Y(y)); endmodule\n"],
  "VHDL": ["top.vhd", "entity top is port(a: in bit; y: out bit); end;\narchitecture r of top is begin\n" +
    "u: entity work.missing port map(a => a, y => y);\nend;\n"],
};
for (const [kind, [name, text]] of Object.entries(incomplete)) {
  test(`what ${kind} lacks is named`, needsNaja, async (t) => {
    const directory = fs.mkdtempSync(path.join(os.tmpdir(), "njs-"));
    t.after(() => fs.rmSync(directory, { recursive: true }));
    const file = path.join(directory, name), lines = [];
    fs.writeFileSync(file, text);
    const args = designArguments([file], {}, directory);
    await new Promise((resolve) => new Backend(python, args, __dirname,
      { message() {}, log: (line) => lines.push(line), exit: resolve }));
    const why = explainFailure(lines, args);
    assert.match(why.text, /: missing isn't defined\./);
    assert.doesNotMatch(why.detail, /Traceback/);
  });
}
