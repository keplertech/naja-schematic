// The interpreter selected in the Python extension is the one used.
"use strict";

const assert = require("node:assert/strict");
const path = require("path");
const vscode = require("vscode");
const { drawing, opened, record } = require("../helpers");

module.exports = async () => {
  assert.ok(vscode.extensions.getExtension("ms-python.python"));
  const view = await opened("najaSchematic.openDesign");
  assert.equal(view.python.python.toLowerCase(),
               path.normalize(process.env.NAJA_SCHEMATIC_TEST_PYTHON).toLowerCase());
  assert.match(await drawing(view, record(view)), /class="instance"/);
};
