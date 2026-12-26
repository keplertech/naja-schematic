"use strict";

const assert = require("node:assert/strict");
const fs = require("node:fs");
const os = require("node:os");
const path = require("node:path");
const test = require("node:test");
const zlib = require("node:zlib");
const { isRtlFile, isRtlText } = require("../src/verilog");

const inModule = (body) => `module t(a, b, y); input a, b; output y;\n${body}\nendmodule\n`;

test("what naja's gate-level reader can't read is RTL", () => {
  for (const code of [
    "`timescale 1ns/1ps\n" + inModule("assign y = a;"),
    "module t(input a, output reg y); endmodule",
    "module t #(parameter W = 3) (input a, output y); endmodule",
    "module t(input logic a, output y); sub u(a, y); endmodule",
    "module t(input [W-1:0] a); endmodule",
    ...["assign y = ~a;", "assign y = a & b;", "assign y = a ? b : 1'b0;", "assign y = a + b;",
        "assign y = a * b;", "always @(*) y = a;", "initial y = 0;", "localparam W = 3;",
        "sub u(.*);"].map(inModule),
  ]) assert.equal(isRtlText(code), true, code);
});

test("a netlist isn't, whatever its names, comments and strings hold", () => {
  for (const code of [
    "/* always @(posedge clk) */ // `timescale\n" + inModule("assign y = a;"),
    ...['(* src = "a.v:1|b.v:2", reg = "r", keep *) wire w;', "wire \\a&b~c[0] ; INV u(.A(\\a&b~c[0] ), .Y(y));",
        "LUT4 #(.INIT(16'hf0_f0), .D(-1), .F(1.5e-3), .M(\"a+b\")) u(.I0(a), .O(y));",
        "wire [-1:0] w; assign w = { a, 1'b1 }; supply0 g; and (y, a, b);",
        "assign y = 4'b1?0z; DFF reg_1 (.if(a), .initial$x(b)); wire logic, begin_1, x$reg;",
        "wire y_reg; defparam u.I = 3;"].map(inModule),
  ]) assert.equal(isRtlText(code), false, code);
});

test("a file cut inside a word, a comment or an attribute", () => {
  for (const end of ["wire reg", "/* a & b", "(* a, reg", "wire \\a&"])
    assert.equal(isRtlText(`module t(a); ${end}`, true), false, end);
});

test("files, compressed or not, large or missing", (t) => {
  const directory = fs.mkdtempSync(path.join(os.tmpdir(), "njs-"));
  t.after(() => fs.rmSync(directory, { recursive: true }));
  const isRtl = (content) => {
    const file = path.join(directory, "t.v");
    fs.writeFileSync(file, content);
    return isRtlFile(file);
  };
  let netlist = "module t(a, y); input a; output y;\n";
  for (let i = 0; i < 60000; ++i) netlist += `INVX${i % 7} \\u&${i * 7919 % 100003} (.A(a), .Y(n${i}));\n`;
  assert.equal(isRtl(netlist), false);
  assert.equal(isRtl(zlib.gzipSync(netlist)), false);
  assert.equal(isRtl(inModule("assign y = ~a;")), true);
  assert.equal(isRtl(zlib.gzipSync(inModule("assign y = ~a;"))), true);
  assert.equal(isRtl(""), false);
  assert.equal(isRtlFile(path.join(directory, "none.v")), false);
});

test("the netlists and RTL of the repository's tests", () => {
  const data = path.join(__dirname, "../../tests/data");
  assert.equal(isRtlFile(path.join(data, "gate_polarity/top.v")), false);
  assert.equal(isRtlFile(path.join(data, "unknown_cells/design.v")), false);
});
