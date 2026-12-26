// Opening, reloading and closing a design, and one that doesn't load.
"use strict";

const assert = require("node:assert/strict");
const fs = require("fs");
const path = require("path");
const vscode = require("vscode");
const { drawing, opened, record, until } = require("../helpers");

const ended = (child) => () => child.exitCode !== null || child.signalCode;

module.exports = async () => {
  const workspace = vscode.workspace.workspaceFolders[0].uri;

  // The configured design is drawn: page, policy, viewer, relay and naja.
  const view = await opened("najaSchematic.openDesign");
  let page = record(view);
  assert.match(await drawing(view, page), /class="instance"/);
  assert.equal(view.status, null);
  assert.deepEqual(page.errors(), []);
  assert.deepEqual(fs.readdirSync(workspace.fsPath).sort(),
    [".vscode", "broken.sv", "operators.sv"], "a load leaves no files in the workspace");

  // Reloading reads the files and the settings again, in a new process.
  const before = view.backend.process;
  fs.appendFileSync(path.join(workspace.fsPath, "operators.sv"),
    "\nmodule added(input logic a, output logic b); ops_leaf u_added(a, b); endmodule\n" +
    "module ops_leaf(input logic a, output logic b); assign b = ~a; endmodule\n");
  await vscode.workspace.getConfiguration("najaSchematic", workspace).update("top", "added");
  page = record(view);
  view.panel.reveal();
  await until("the panel", () => view.panel.active);
  await vscode.commands.executeCommand("najaSchematic.reload");
  await until("the old process's end", ended(before));
  assert.match(await drawing(view, page), /data-path="u_added"/);

  // Closing the tab ends the process.
  const last = view.backend.process;
  view.panel.dispose();
  await until("the process's end", ended(last));

  // A design that doesn't load says why, in the panel.
  const broken = await opened("najaSchematic.open", vscode.Uri.joinPath(workspace, "broken.sv"));
  await until("the failure", () => broken.status?.failed);
  assert.match(broken.status.text, /couldn't be loaded/);
  assert.notEqual(broken.status.detail, "");
  assert.doesNotMatch(broken.status.detail, /Traceback/);
  broken.panel.dispose();

  // One RTL .v file is read as RTL; a module defined elsewhere is named, and
  // drawn as a box once unknown modules are allowed.
  const rtl = vscode.Uri.joinPath(workspace, "core.v");
  fs.writeFileSync(rtl.fsPath, "`timescale 1ns/1ps\nmodule core(input a, output y);\n" +
    "  wire n = ~a;\n  SRAM u_sram(.A(n), .Y(y));\nendmodule\n");
  await vscode.workspace.getConfiguration("najaSchematic", workspace).update("top", undefined);
  const lacking = await opened("najaSchematic.open", rtl);
  await until("the failure", () => lacking.status?.failed);
  assert.match(lacking.status.text, /SRAM isn't defined/);
  await vscode.workspace.getConfiguration("najaSchematic", workspace).update("allowUnknownDesigns", true);
  page = record(lacking);
  lacking.receive({ type: "command", run: lacking.run, command: "reload" });  // Try Again
  assert.match(await drawing(lacking, page), /data-path="u_sram"/);
  lacking.panel.dispose();
};
