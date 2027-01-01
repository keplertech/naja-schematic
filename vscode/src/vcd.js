// The signals a VCD file declares, as nets of the design simulated. Only the
// header is read: the waveform viewer has the values. No `vscode` here:
// test/vcd.test.js runs it alone.
"use strict";

const fs = require("fs");

const NOT_BITS = new Set(["parameter", "real", "realtime", "real_parameter", "event", "string"]);

/** The header's text: up to $enddefinitions, however long the trace is. */
async function readHeader(file) {
  const END = "$enddefinitions";
  const chunks = [];
  let tail = "";
  for await (const chunk of fs.createReadStream(file, { encoding: "latin1", highWaterMark: 1 << 20 })) {
    const seen = tail + chunk;  // the keyword may lie across two chunks
    const end = seen.indexOf(END);
    if (end >= 0) return chunks.join("") + seen.slice(0, end);
    tail = seen.slice(-END.length);
    chunks.push(seen.slice(0, -END.length));
  }
  throw new Error(`${file} isn't a VCD file.`);
}

/**
 * {timescale: {magnitude, unit}, scopes: [{names, modules}], signals:
 * [{scopes: [{name, module}], name, width, code, msb, lsb}]}, msb and lsb null for a
 * scalar. Signals with one code are one signal under several names.
 */
function parseHeader(text) {
  const header = { timescale: { magnitude: 1, unit: "tick" }, scopes: [], signals: [] };
  const stack = [];
  for (const [, keyword, body] of text.matchAll(/\$(\w+)\s+([^]*?)\s*\$end(?=\s|$)/g)) {
    const words = body.split(/\s+/);
    if (keyword === "timescale") {
      const [, magnitude, unit] = body.match(/^(\d+)\s*([munpf]?s)$/) ?? [];
      if (unit) header.timescale = { magnitude: Number(magnitude), unit };
    } else if (keyword === "scope") {
      stack.push({ name: words[1], module: words[0] === "module" });
      if (words[0] === "module") header.scopes.push([...stack]);
    } else if (keyword === "upscope") {
      stack.pop();
    } else if (keyword === "var" && !NOT_BITS.has(words[0])) {
      const [, width, code, declared, separate] = words;
      // "data [7:0]", or "data[7:0]" from some simulators.
      const [, name, attached] = declared.match(/^(.+?)(\[-?\d+:-?\d+\])?$/);
      const range = (separate ?? attached ?? "").match(/^\[(-?\d+)(?::(-?\d+))?\]$/);
      header.signals.push({
        scopes: [...stack], name, width: Number(width), code,
        msb: range ? Number(range[1]) : null,
        lsb: range ? Number(range[2] ?? range[1]) : null,
      });
    }
  }
  return header;
}

const inside = (signal, scope) =>
  scope.every(({ name }, i) => signal.scopes[i]?.name === name);

/**
 * The module scopes that can be the design `top`, {ports, instances} by name:
 * those declaring every one of its ports, and, as a wrapper often has the
 * ports of what it wraps, holding no module that isn't one of its instances
 * (null: not known).
 */
function designScopes(header, { ports, instances }) {
  const withPorts = header.scopes.filter((scope) => {
    const names = new Set(header.signals
      .filter((s) => s.scopes.length === scope.length && inside(s, scope)).map((s) => s.name));
    return ports.every((port) => names.has(port));
  });
  if (!instances) return withPorts;
  const known = new Set(instances);
  const matching = withPorts.filter((scope) => header.scopes.every((inner) =>
    inner.length !== scope.length + 1 || !inside({ scopes: inner }, scope) || known.has(inner.at(-1).name)));
  // An instance the schematic doesn't show (one with no net) may be in the trace.
  return matching.length ? matching : withPorts;
}

/**
 * The signals from `scope` down as nets of `top`, the module it's an instance
 * of: {path, net} as naja names them, `wave` the name in the trace.
 */
function designSignals(header, scope, top) {
  return header.signals.filter((s) => inside(s, scope)).map((s) => ({
    ...netOf(s.scopes.slice(scope.length), s.name, top),
    wave: [...s.scopes.map(({ name }) => name), s.name].join("."),
    width: s.width, code: s.code, msb: s.msb, lsb: s.lsb,
  }));
}

// A module scope is an instance. What is declared in a generate block is named
// after the block's whole path from the top module, joined with "_": naja has
// no level for the block. As demo/waves/vcd.js.
function netOf(scopes, name, top) {
  const path = [];
  let full = top, inBlock = false;
  for (const scope of scopes) {
    full += "_" + scope.name;
    if (scope.module) path.push(inBlock ? full : scope.name);
    inBlock = !scope.module;
  }
  return { path, net: inBlock ? `${full}_${name}` : name };
}

module.exports = { designScopes, designSignals, parseHeader, readHeader };
