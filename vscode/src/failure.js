// Why a design didn't load, from what naja-schematic wrote: what to tell the
// user, rather than a Python traceback. No `vscode` here:
// test/failure.test.js runs it alone.
"use strict";

const SHOWN = 12;  // lines
const RAISED = /^(?:[A-Za-z_]\w*\.)*([A-Za-z_]\w*(?:Error|Exception)): /;

// A module, cell or entity nothing defines, as each of naja's readers says it.
const MISSING = [
  /error: unknown module '([^']+)'/g,             // SystemVerilog
  /: (\S+) cannot be found in SNL while constructing instance/g,  // netlist
  /missing entity: (\S+) in '/g,                  // VHDL
];

/**
 * `lines`: its log, `args`: designArguments()'s. Returns {text, detail}, or
 * null when the log ends with no error of naja's.
 */
function explainFailure(lines, args) {
  const start = lines.findLastIndex((line) => RAISED.test(line));
  if (start < 0) return null;
  const type = RAISED.exec(lines[start])[1];
  const said = [lines[start].replace(RAISED, ""), ...lines.slice(start + 1)];
  while (said.length && !said.at(-1).trim()) said.pop();
  const detail = said.slice(0, SHOWN).join("\n") +
    (said.length > SHOWN ? `\n(${said.length - SHOWN} more lines in the log)` : "");

  const message = said.join("\n");
  const missing = [...new Set(MISSING.flatMap((form) => [...message.matchAll(form)].map((m) => m[1])))];
  if (missing.length) {
    const names = missing.slice(0, 5).join(", ") +
      (missing.length > 5 ? ` and ${missing.length - 5} more` : "");
    const are = missing.length > 1 ? "aren't" : "isn't";
    let fix;
    if (args.includes("--verilog"))
      fix = "Name the Liberty files of its cells in the najaSchematic.liberty setting, " +
        "or turn on najaSchematic.allowUnknownDesigns to draw unknown cells as boxes.";
    else if (args.includes("--vhdl"))
      fix = "Select all the design's files in the Explorer, then Open Schematic.";
    else
      fix = "Select all the design's files in the Explorer, then Open Schematic; " +
        "or turn on najaSchematic.allowUnknownDesigns to draw what is missing as boxes.";
    return { text: `The design couldn't be loaded: ${names} ${are} defined. ${fix}`, detail };
  }
  if (type === "SystemVerilogUnsupportedError")
    return { text: "The design couldn't be loaded: it has code that can't be drawn as a circuit. " +
                   "If that's a testbench, open the design without it.", detail };
  return { text: "The design couldn't be loaded.", detail };
}

module.exports = { explainFailure };
