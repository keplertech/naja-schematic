// The naja-schematic package in the extension's own virtual environment:
// installing it and keeping it at the latest release. No `vscode` here:
// test/package.test.js runs it alone.
"use strict";

const { execFile } = require("child_process");
const path = require("path");
const { promisify } = require("util");

// What the package needs (python/pyproject.toml's requires-python).
const SUPPORTED = "import sys; sys.exit(sys.version_info < (3, 10))";

const venvPython = (venv) => process.platform === "win32"
  ? path.join(venv, "Scripts", "python.exe") : path.join(venv, "bin", "python");

async function run(command, args, log) {
  log([command, ...args].join(" "));
  const { stdout, stderr } = await promisify(execFile)(command, args, { maxBuffer: 1 << 26 });
  for (const text of [stdout, stderr]) if (text.trim()) log(text.trim());
}

/** The first of `candidates` that runs and is recent enough, else null. */
async function supportedPython(candidates) {
  for (const python of new Set(candidates.filter(Boolean))) {
    try {
      await promisify(execFile)(python, ["-c", SUPPORTED], { timeout: 30000 });
      return python;
    } catch {
      // Not there, or too old.
    }
  }
  return null;
}

/** Makes `venv` anew, from the first fitting one of `pythons`, with the latest release. */
async function installPackage(venv, pythons, log) {
  const python = await supportedPython(pythons);
  if (!python) throw new Error("Python 3.10 or later wasn't found.");
  // --clear: one that's there is broken, or it would be used.
  await run(python, ["-m", "venv", "--clear", venv], log);
  await run(venvPython(venv), ["-m", "pip", "install", "naja-schematic"], log);
}

/** Upgrades the package in `venv` to the latest release; gives up soon when offline. */
const updatePackage = (venv, log) => run(venvPython(venv),
  ["-m", "pip", "install", "--upgrade", "--retries", "0", "--timeout", "10",
   "--disable-pip-version-check", "naja-schematic"], log);

module.exports = { installPackage, supportedPython, updatePackage, venvPython };
