// Go to Source, the VSCode side: opens what sources.js found.
"use strict";

const fs = require("fs/promises");
const path = require("path");
const vscode = require("vscode");

// Documents holding the text of files VSCode can't show: gzip-compressed.
const SCHEME = "naja-schematic-source";
const texts = new Map();

function registerSourceDocuments() {
  return vscode.Disposable.from(
    vscode.workspace.registerTextDocumentContentProvider(SCHEME, {
      provideTextDocumentContent: (uri) => texts.get(uri.toString()) ?? "",
    }),
    vscode.workspace.onDidCloseTextDocument(({ uri }) => texts.delete(uri.toString())));
}

async function isGzip(file) {
  const handle = await fs.open(file);
  try {
    const { buffer, bytesRead } = await handle.read(Buffer.alloc(2), 0, 2, 0);
    return bytesRead === 2 && buffer[0] === 0x1f && buffer[1] === 0x8b;
  } finally {
    await handle.close();
  }
}

/** The document to open for a location. */
async function documentUri(location) {
  if (!await isGzip(location.path)) return vscode.Uri.file(location.path);
  // Without .gz, so it's colored; the query tells apart a big file's windows,
  // and a file loaded again since.
  const { mtimeMs } = await fs.stat(location.path);
  const uri = vscode.Uri.file(location.path.replace(/\.gz$/i, ""))
    .with({ scheme: SCHEME, query: `line=${location.firstLine}&time=${mtimeMs}` });
  // Only the lines around the reference are sent of a big file: blank ones
  // before them keep the file's line numbers.
  texts.set(uri.toString(), "\n".repeat(location.firstLine - 1) + location.text);
  return uri;
}

/** Where to open an editor next to `panel`: a group already there, else a new one. */
function columnBeside(panel) {
  const others = vscode.window.tabGroups.all.filter((g) => g.viewColumn !== panel.viewColumn);
  const withEditor = others.find((g) => g.activeTab?.input instanceof vscode.TabInputText);
  return (withEditor ?? others[0])?.viewColumn ?? vscode.ViewColumn.Beside;
}

async function choose(subject, locations) {
  const items = locations.map((location) => ({
    label: location.label,
    description: `${path.basename(location.file)}${location.line ? `:${location.line}` : ""}`,
    detail: location.found ? location.path : `${location.file} (not found)`,
    location,
  }));
  return (await vscode.window.showQuickPick(items, {
    title: `Sources of ${subject}`, placeHolder: "Source to open", matchOnDescription: true,
  }))?.location;
}

/** Opens one of an object's sources beside `view`: the only one, or the one chosen. */
async function goToSource(view, subject, locations) {
  if (!locations.length) {
    vscode.window.showInformationMessage(`No source is recorded for ${subject || "this object"}.`);
    return;
  }
  const location = locations.length === 1 ? locations[0] : await choose(subject, locations);
  if (!location) return;
  if (!location.found) {
    const choice = await vscode.window.showErrorMessage(
      `${location.file || "The source file"} can't be read. Relative paths are looked up in ` +
      "najaSchematic.sourceRoots, then in the working directory.", "Open Settings");
    if (choice)
      vscode.commands.executeCommand("workbench.action.openSettings", "najaSchematic.sourceRoots");
    return;
  }
  try {
    // Not showTextDocument(): extensions aren't given documents over 50 MB.
    await vscode.commands.executeCommand("vscode.open", await documentUri(location), {
      viewColumn: columnBeside(view.panel),
      preview: true,
      ...(location.range && { selection: new vscode.Range(...location.range) }),
    });
  } catch (error) {
    vscode.window.showErrorMessage(`Couldn't open ${location.path}: ${error.message}`);
    return;
  }
  if (location.stale) {
    const run = view.run;
    const choice = await vscode.window.showWarningMessage(
      `${path.basename(location.path)} changed after the design was loaded: ` +
      "the lines may be off until it's loaded again.", "Reload Design");
    if (choice && !view.disposed && view.run === run) view.load();
  }
}

module.exports = { SCHEME, goToSource, registerSourceDocuments };
