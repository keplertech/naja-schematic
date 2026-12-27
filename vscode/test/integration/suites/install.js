// The extension has no environment of its own yet: it's offered, made and used.
"use strict";

const assert = require("node:assert/strict");
const vscode = require("vscode");
const { drawing, opened, record } = require("../helpers");

module.exports = async () => {
  const showErrorMessage = vscode.window.showErrorMessage;
  const errors = [];
  vscode.window.showErrorMessage = async (message, ...choices) => {
    errors.push(message);
    return choices.find((choice) => choice === "Install");
  };
  let view;
  try {
    view = await opened("najaSchematic.openDesign");
  } catch (error) {
    throw new Error(`${error.message}; messages: ${errors.join(" | ")}`);
  } finally {
    vscode.window.showErrorMessage = showErrorMessage;
  }
  assert.equal(errors.length, 1);
  assert.match(errors[0], /naja-schematic Python package/);
  assert.match(view.python.python, /globalStorage/);
  assert.match(await drawing(view, record(view)), /class="instance"/);

  // The next one finds it, with nothing to ask.
  const again = await opened("najaSchematic.openDesign");
  assert.equal(again.python.python, view.python.python);
};
