// Go to Source: from the viewer to VSCode's own editor.
"use strict";

const assert = require("node:assert/strict");
const fs = require("fs");
const path = require("path");
const vscode = require("vscode");
const { canvas, drawing, opened, record, until } = require("../helpers");

const root = () => vscode.workspace.workspaceFolders[0].uri.fsPath;

/** Asks for an object's sources, as the viewer's Go to Source does. */
const ask = (view, address) => view.receive({
  type: "request", run: view.run, json: JSON.stringify({ request: "get_sources", ...address }),
});

/** The editor opened on `file`, with its selected text. */
const editor = (file, scheme = "file") => until(`an editor on ${file}`, () => {
  const found = vscode.window.activeTextEditor;
  return found?.document.uri.scheme === scheme && !found.selection.isEmpty &&
    path.relative(path.join(root(), file), found.document.uri.fsPath) === "" && found;
});
const selected = ({ document, selection }) => document.getText(selection);

/** Answers VSCode's `method` (showQuickPick, ...) with `answer`, once. */
function answerNext(method, answer) {
  const original = vscode.window[method];
  return new Promise((resolve) => {
    vscode.window[method] = async (...args) => {
      vscode.window[method] = original;
      resolve(args);
      return answer(...args);
    };
  });
}

module.exports = async () => {
  const view = await opened("najaSchematic.openDesign");
  const page = record(view);
  await drawing(view, page);

  // From the viewer's own menu, on the tree's root: the top's definition.
  const { click } = await canvas();
  await click(53, 79, "right");
  await click(100, 144);
  await until("the menu's request", () => page.request("get_sources"));
  assert.deepEqual(page.request("get_sources").id_path, []);
  const top = await editor("gate/alu_syn.v");
  assert.match(selected(top), /^module top\b/);
  assert.notEqual(top.viewColumn, view.panel.viewColumn);
  const groups = vscode.window.tabGroups.all.length;

  // A gate has its line in the netlist and its RTL: VSCode asks which.
  let asked = answerNext("showQuickPick", (items) => items.find((i) => i.label === "Origin 1"));
  ask(view, { kind: "instance", path: ["u_alu", "g0"] });
  const [items] = await asked;
  assert.deepEqual(items.map((i) => `${i.label} ${i.description}`),
    ["Declaration alu_syn.v:10", "Origin 1 alu.v:2", "Origin 2 alu.v:1"]);
  assert.equal(selected(await editor("rtl/alu.v")), "a[0] & a[1]");
  assert.equal(vscode.window.tabGroups.all.length, groups, "the same group is used again");

  // A file that isn't there says where it was looked for.
  asked = answerNext("showErrorMessage", () => undefined);
  const picked = answerNext("showQuickPick", (all) => all.find((i) => /top\.v/.test(i.description)));
  ask(view, { kind: "instance", path: ["u_alu"] });
  await picked;
  assert.match((await asked)[0], /top\.v can't be read.*sourceRoots/);

  // A file changed since the load: a warning, whose button loads it again.
  const later = new Date(Date.now() + 5000);
  fs.utimesSync(path.join(root(), "gate/alu_syn.v"), later, later);
  asked = answerNext("showWarningMessage", (message, button) => button);
  ask(view, { kind: "instance", id_path: [] });
  assert.match((await asked)[0], /alu_syn\.v changed after the design was loaded/);
  await until("the reload", () => view.run === 2);
  view.panel.dispose();

  // A compressed netlist's text, in an editor of its own.
  const compressed = await opened("najaSchematic.open",
    vscode.Uri.file(path.join(root(), "gate/alu_syn.v.gz")));
  await drawing(compressed, record(compressed));
  ask(compressed, { kind: "instance", id_path: [] });
  assert.match(selected(await editor("gate/alu_syn.v", "naja-schematic-source")), /^module top\b/);
};
