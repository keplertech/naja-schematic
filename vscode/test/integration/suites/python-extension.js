// The extension's own environment is made with the interpreter selected in
// the Python extension, and used even though that one has the package.
"use strict";

const assert = require("node:assert/strict");
const fs = require("fs");
const path = require("path");
const vscode = require("vscode");
const { drawing, opened, record } = require("../helpers");

module.exports = async () => {
  assert.ok(vscode.extensions.getExtension("ms-python.python"));
  const showErrorMessage = vscode.window.showErrorMessage;
  vscode.window.showErrorMessage = async (message, ...choices) =>
    choices.find((choice) => choice === "Install");
  let view;
  try {
    view = await opened("najaSchematic.openDesign");
  } finally {
    vscode.window.showErrorMessage = showErrorMessage;
  }
  const python = view.python.python;
  assert.match(python, /globalStorage/);
  // Python 3.11 and later write the command that made it.
  const config = fs.readFileSync(path.join(path.dirname(python), "../pyvenv.cfg"), "utf8");
  assert.ok(config.toLowerCase().includes(
    `command = ${path.normalize(process.env.NAJA_SCHEMATIC_TEST_PYTHON)}`.toLowerCase()), config);
  assert.match(await drawing(view, record(view)), /class="instance"/);
};
