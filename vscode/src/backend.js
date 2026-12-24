// The Python side: finding an interpreter with the naja-schematic package,
// and running `naja-schematic --stdio`, which holds the design and answers
// the viewer. No `vscode` here: test/backend.test.js runs it alone.
"use strict";

const { execFile, spawn } = require("child_process");
const { StringDecoder } = require("string_decoder");

// The viewer is the one shipped in the package that answers it, so the two
// always speak the same protocol.
const PROBE = `
import json, naja_schematic, najaeda
from naja_schematic._bundle import bundle_path
b = bundle_path()
print(json.dumps({"version": naja_schematic.__version__, "bundle": str(b.resolve()) if b else None}))
`;

/** `{python, version, bundle}` if `python` has naja-schematic, else null. */
function probe(python) {
  return new Promise((resolve) => {
    execFile(python, ["-c", PROBE], { timeout: 30000 }, (error, stdout) => {
      if (error) return resolve(null);
      try {
        resolve({ python, ...JSON.parse(stdout.trim().split("\n").pop()) });
      } catch {
        resolve(null);
      }
    });
  });
}

/** The first of `candidates` that has the package, with its viewer. */
async function findBackend(candidates) {
  for (const python of new Set(candidates.filter(Boolean))) {
    const found = await probe(python);
    if (found?.bundle) return found;
  }
  return null;
}

/** Calls `onLine` with each complete line of a stream's chunks. */
function lineSplitter(onLine) {
  const decoder = new StringDecoder("utf8");
  let parts = [];  // of the line still open: a reply can be megabytes
  return (chunk) => {
    const lines = decoder.write(chunk).split("\n");
    parts.push(lines[0]);
    for (let i = 1; i < lines.length; ++i) {
      onLine(parts.join("").replace(/\r$/, ""));
      parts = [lines[i]];
    }
  };
}

/** One `naja-schematic --stdio` process: one loaded design. */
class Backend {
  /** `on`: {message(json), log(line), exit(description)}; none is called after stop(). */
  constructor(python, args, cwd, on) {
    this.stopped = false;
    const call = (name) => (value) => { if (!this.stopped) on[name](value); };
    this.process = spawn(python, ["-m", "naja_schematic", "--stdio", ...args], {
      cwd, env: { ...process.env, PYTHONUNBUFFERED: "1", PYTHONIOENCODING: "utf-8" },
    });
    const message = call("message"), exit = call("exit");
    this.process.stdout.on("data", lineSplitter((line) => { if (line) message(line); }));
    this.process.stderr.on("data", lineSplitter(call("log")));
    // Requests may still be written while it dies; "close" reports that.
    this.process.stdin.on("error", () => {});
    this.process.on("error", (error) => { exit(error.message); this.stopped = true; });
    this.process.on("close", (code, signal) =>
      exit(signal ? `stopped by ${signal}` : `exit code ${code}`));
  }

  send(json) {
    if (!this.stopped && this.process.stdin.writable) this.process.stdin.write(json + "\n");
  }

  stop() {
    if (this.stopped) return;
    this.stopped = true;
    // Killed, not only closed: it may be minutes into loading a design.
    this.process.kill();
  }
}

module.exports = { Backend, findBackend, lineSplitter, probe };
