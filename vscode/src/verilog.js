// Whether a .v file is RTL or a gate-level netlist, from what it contains.
// No `vscode` here: test/verilog.test.js runs it alone.
"use strict";

const fs = require("fs");
const zlib = require("zlib");

// What is read of a file, which may be a netlist of gigabytes: RTL shows
// itself well before (`timescale, a port declared reg, a first operator).
const READ = 1 << 20;

// What a netlist has no use for and may hold anything: comments, strings,
// escaped names. Then attributes, and numbers with a base or an exponent.
const OPAQUE = /\/\/.*|\/\*[^]*?(?:\*\/|$)|"(?:\\.|[^"\\\n])*(?:"|$)?|\\\S+/g;
const ATTRIBUTE = /\(\*(?!\s*\))[^]*?(?:\*\)|$)/g;
const NUMBER = /'[sS]?[bodhBODH]\s*[0-9a-fA-FxXzZ?_]+|\b\d[\d_]*(?:\.\d+)?[eE][-+]?\d+/g;

// What naja's gate-level reader can't read (its VerilogScanner.ll): any other
// character, an operator between two operands, a behavioral keyword.
const RTL = [
  /[^\w$\s.,;:()[\]{}#='*+-]/,
  /[\w$)\]}]\s*[-+*]/,
  /\.\s*\*/,
  /(?<![\w$.])(?:always|always_comb|always_ff|always_latch|initial|reg|integer|real|parameter|localparam|genvar|generate|function|task|begin|case|casex|casez|if|for|specify|signed|tri)(?![\w$])/,
  /(?<![\w$.])(?:input|output|inout)\s+(?:logic|bit)\s*[\w$[]/,
];

/** `text`: a file's start; `cut`: there's more of it. */
function isRtlText(text, cut = false) {
  let code = text.replace(OPAQUE, " ").replace(ATTRIBUTE, " ").replace(NUMBER, " 0 ");
  if (cut) code = code.replace(/[\w$]+$/, "");  // maybe only the start of a word
  return RTL.some((sign) => sign.test(code));
}

/** False too for a file that can't be read: naja says why. */
function isRtlFile(file) {
  let descriptor;
  try {
    descriptor = fs.openSync(file);
    const buffer = Buffer.alloc(READ);
    const size = fs.readSync(descriptor, buffer, 0, READ, 0);
    let bytes = buffer.subarray(0, size);
    // Compressed: known by its content, as naja does. Its end may be missing.
    if (bytes[0] === 0x1f && bytes[1] === 0x8b)
      bytes = zlib.gunzipSync(bytes.subarray(0, READ / 8), { finishFlush: zlib.constants.Z_SYNC_FLUSH });
    return isRtlText(bytes.toString("latin1"), size === READ || bytes.buffer !== buffer.buffer);
  } catch {
    return false;
  } finally {
    if (descriptor !== undefined) fs.closeSync(descriptor);
  }
}

module.exports = { isRtlFile, isRtlText };
