// The viewer's menus and keys inside VSCode, with a real mouse and keyboard.
"use strict";

const assert = require("node:assert/strict");
const fs = require("fs");
const path = require("path");
const vscode = require("vscode");
const { drawing, opened, record, sleep, until, workbench } = require("../helpers");

module.exports = async () => {
  const view = await opened("najaSchematic.openDesign");
  const page = record(view);
  await drawing(view, page);

  const window = await workbench();
  const canvas = await until("the viewer's canvas", async () => {
    for (const frame of window.frames()) {
      const found = await frame.$("#canvas").catch(() => null);
      if (found) return found;
    }
  });
  const box = await canvas.boundingBox();
  // The viewer sees input once per frame: leave it some between events.
  const click = async (x, y) => {
    await window.mouse.move(box.x + x, box.y + y);
    await sleep(200);
    await window.mouse.down();
    await sleep(200);
    await window.mouse.up();
    await sleep(200);
  };

  // File > Export Schematic as SVG... asks where, with VSCode's dialog.
  const target = path.join(vscode.workspace.workspaceFolders[0].uri.fsPath, "saved.svg");
  const showSaveDialog = vscode.window.showSaveDialog;
  let suggested;
  vscode.window.showSaveDialog = async (options) => {
    suggested = options.defaultUri;
    return vscode.Uri.file(target);
  };
  try {
    await click(23, 11);
    await click(60, 36);
    await until("the saved SVG", () => fs.existsSync(target) && fs.statSync(target).size);
  } finally {
    vscode.window.showSaveDialog = showSaveDialog;
  }
  assert.equal(path.basename(suggested.fsPath), "schematic.svg");
  assert.match(fs.readFileSync(target, "utf8"), /^[^]*<svg[^]*<\/svg>\s*$/);

  // Ctrl+F is the viewer's Find Instance, and typing goes to it.
  await click(100, 200);
  await window.keyboard.press("Control+KeyF", { delay: 100 });
  await sleep(500);
  await window.keyboard.type("abc", { delay: 100 });
  await until("the search", () => page.request("search_instances")?.pattern === "abc");
  await window.keyboard.press("Escape", { delay: 100 });

  // Ctrl+K clears the viewer's nets, and doesn't start a VSCode chord.
  await window.keyboard.press("Control+KeyK", { delay: 100 });
  await sleep(500);
  assert.equal(await window.getByText(/was pressed/).count(), 0);

  // Keys the viewer doesn't use still reach VSCode.
  await window.keyboard.press("F1", { delay: 100 });
  await until("the command palette", () => window.locator(".quick-input-widget").isVisible());
  assert.deepEqual(page.errors(), []);
};
