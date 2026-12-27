// Installing and upgrading, with pip reading made-up releases from a
// directory: nothing is downloaded.
"use strict";

const assert = require("node:assert/strict");
const { execFileSync } = require("node:child_process");
const fs = require("node:fs");
const os = require("node:os");
const path = require("node:path");
const test = require("node:test");
const { installPackage, supportedPython, updatePackage, venvPython } = require("../src/package");

const python = process.env.NAJA_SCHEMATIC_TEST_PYTHON;

const WHEEL = `
import sys, zipfile
directory, version = sys.argv[1:]
info = f"naja_schematic-{version}.dist-info/"
with zipfile.ZipFile(f"{directory}/naja_schematic-{version}-py3-none-any.whl", "w") as wheel:
    wheel.writestr("naja_schematic.py", f"__version__ = '{version}'\\n")
    wheel.writestr(info + "METADATA", f"Metadata-Version: 2.1\\nName: naja-schematic\\nVersion: {version}\\n")
    wheel.writestr(info + "WHEEL", "Wheel-Version: 1.0\\nGenerator: test\\nRoot-Is-Purelib: true\\nTag: py3-none-any\\n")
    wheel.writestr(info + "RECORD", "")
`;

test("an interpreter that doesn't run isn't one to install with", async () => {
  assert.equal(await supportedPython([null, "/nowhere/python"]), null);
  await assert.rejects(installPackage("/nowhere/venv", ["/nowhere/python"], () => {}), /3\.10/);
});

test("the package is installed, then follows the releases",
     { skip: python ? false : "no NAJA_SCHEMATIC_TEST_PYTHON", timeout: 120000 }, async (t) => {
  const root = fs.mkdtempSync(path.join(os.tmpdir(), "njs-"));
  const releases = path.join(root, "releases"), venv = path.join(root, "venv");
  fs.mkdirSync(releases);
  const pip = { PIP_NO_INDEX: "1", PIP_FIND_LINKS: releases };
  const before = Object.fromEntries(Object.keys(pip).map((name) => [name, process.env[name]]));
  Object.assign(process.env, pip);
  t.after(() => {
    for (const [name, value] of Object.entries(before)) {
      if (value === undefined) delete process.env[name];
      else process.env[name] = value;
    }
    fs.rmSync(root, { recursive: true, force: true });
  });
  const release = (version) => execFileSync(python, ["-c", WHEEL, releases, version]);
  // Isolated (-I): a checkout on PYTHONPATH isn't the installed one.
  const installed = () => execFileSync(venvPython(venv),
    ["-I", "-c", "import naja_schematic; print(naja_schematic.__version__)"]).toString().trim();

  release("1.0");
  await installPackage(venv, ["/nowhere/python", python], () => {});
  assert.equal(installed(), "1.0");
  await updatePackage(venv, () => {});
  assert.equal(installed(), "1.0");
  release("1.1");
  await updatePackage(venv, () => {});
  assert.equal(installed(), "1.1");
  // A failed update leaves what was there.
  fs.writeFileSync(path.join(releases, "naja_schematic-1.2-py3-none-any.whl"), "damaged");
  await assert.rejects(updatePackage(venv, () => {}));
  assert.equal(installed(), "1.1");
});
