"use strict";

const assert = require("node:assert/strict");
const fs = require("fs");
const os = require("os");
const path = require("path");
const test = require("node:test");
const { pathToFileURL } = require("url");
const zlib = require("zlib");
const { designScopes, designSignals, parseHeader, readHeader } = require("../src/vcd");

const repository = path.join(__dirname, "../..");
const names = (scopes) => scopes.map((scope) => scope.map(({ name }) => name).join("."));

test("a trace's signals are the nets the live demo reads in it", async () => {
  const text = zlib.gunzipSync(
    fs.readFileSync(path.join(repository, "demo/designs/serv/hello.vcd.gz"))).toString();
  const { readVcd } = await import(pathToFileURL(path.join(repository, "demo/waves/vcd.js")));
  const expected = readVcd(text, ["hello_tb", "serv_rf_top"], "serv_rf_top").signals
    .map(({ changes, ...signal }) => signal);
  const header = parseHeader(text.slice(0, text.indexOf("$enddefinitions")));
  // The core has all the ports of the top around it.
  const ports = ["clk", "i_rst", "o_ibus_adr", "i_ibus_rdt"];
  assert.deepEqual(names(designScopes(header, { ports, instances: null })),
                   ["hello_tb.serv_rf_top", "hello_tb.serv_rf_top.cpu"]);
  const scopes = designScopes(header, { ports, instances: ["cpu", "rf_ram", "rf_ram_if", ""] });
  assert.deepEqual(names(scopes), ["hello_tb.serv_rf_top"]);
  const signals = designSignals(header, scopes[0], "serv_rf_top");
  assert.ok(signals.length > 500);
  assert.deepEqual(signals.map(({ width, code, ...signal }) => signal), expected);
  assert.deepEqual(header.timescale, { magnitude: 1, unit: "ns" });
});

test("ranges, timescales and what isn't bits", () => {
  const { signals, timescale } = parseHeader(`$timescale 10 ps $end
$scope module tb $end
$var wire 8 ! a [7:0] $end $var wire 8 " b[0:7] $end
$var reg 1 # c $end $var wire 1 $ d [3] $end
$var real 64 % r $end $var parameter 32 & P $end
$upscope $end`);
  assert.deepEqual(timescale, { magnitude: 10, unit: "ps" });
  assert.deepEqual(signals.map((s) => [s.name, s.width, s.msb, s.lsb]),
                   [["a", 8, 7, 0], ["b", 8, 0, 7], ["c", 1, null, null], ["d", 1, 3, 3]]);
});

test("only the header is read, wherever the chunks end", async () => {
  const file = path.join(fs.mkdtempSync(path.join(os.tmpdir(), "njs-vcd-")), "t.vcd");
  const before = "$comment " + "x".repeat((1 << 20) - 20) + " $end\n";
  fs.writeFileSync(file, before + "$enddefinitions $end\n#0\n" + "1!\n".repeat(1 << 20));
  assert.equal(await readHeader(file), before);
  fs.writeFileSync(file, "module m; endmodule\n");
  await assert.rejects(readHeader(file), /isn't a VCD file/);
});
