// Go to Source, the VSCode side: opens what sources.js found. And the way back:
// what an editor's lines became (view.js, find()).
"use strict";

const fs = require("fs/promises");
const path = require("path");
const vscode = require("vscode");

// Documents holding the {text, file} of files VSCode can't show: gzip-compressed.
const SCHEME = "naja-schematic-source";
const texts = new Map();

function registerSourceDocuments() {
  return vscode.Disposable.from(
    vscode.workspace.registerTextDocumentContentProvider(SCHEME, {
      provideTextDocumentContent: (uri) => texts.get(uri.toString())?.text ?? "",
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
  texts.set(uri.toString(), {
    text: "\n".repeat(location.firstLine - 1) + location.text, file: location.path,
  });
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
  if (location.stale) await warnStale(view, location.path);
}

/** Warns that a file's lines may not be the loaded design's; its button loads it again. */
async function warnStale(view, file, document) {
  const run = view.run;
  const choice = await vscode.window.showWarningMessage(
    `${path.basename(file)} changed after the design was loaded: ` +
    "the lines may be off until it's loaded again.",
    document?.isDirty ? "Save and Reload" : "Reload Design");
  if (!choice || view.disposed || view.run !== run) return;
  if (document?.isDirty && !await document.save()) return;
  view.load();
}

/**
 * Draws what the active editor's selected lines became, in place of what the
 * schematic shows or (`add`) in it: in the first of `views` whose design has
 * something from them.
 */
async function showInSchematic(views, add) {
  const editor = vscode.window.activeTextEditor;
  if (!editor) return;
  const { document, selection } = editor;
  const file = document.uri.scheme === "file" ? document.uri.fsPath
                                              : texts.get(document.uri.toString())?.file;
  if (!file) {
    vscode.window.showErrorMessage(`Not a file on disk: ${document.uri.path}`);
    return;
  }
  const line = selection.start.line + 1;
  // A selection ending at a line's start doesn't take that line.
  const endLine = Math.max(line, selection.end.line + (selection.end.character ? 1 : 0));
  const loaded = views.filter((view) => view.loaded);
  if (!loaded.length) {
    vscode.window.showInformationMessage(views.length
      ? "The design isn't loaded yet." : "Open a schematic of the design first (Open Schematic).");
    return;
  }
  let referenced = null;  // a view whose design has something from the file
  for (const view of loaded) {
    const reply = await view.find({ file, line, end_line: endLine, add });
    if (!reply) continue;  // it ended, or was loaded again, meanwhile
    if (reply.instances.length || reply.nets.length) {
      view.panel.reveal(undefined, true);
      if (reply.stale || document.isDirty) await warnStale(view, file, document);
      return;
    }
    if (reply.referenced) referenced ??= { view, stale: reply.stale };
  }
  if (!referenced) {
    vscode.window.showInformationMessage(
      `Nothing in the open schematic's design comes from ${path.basename(file)}.`);
  } else if (referenced.stale || document.isDirty) {
    await warnStale(referenced.view, file, document);
  } else {
    vscode.window.showInformationMessage(endLine > line
      ? `Nothing in the design comes from lines ${line} to ${endLine}.`
      : `Nothing in the design comes from line ${line}.`);
  }
}

module.exports = { SCHEME, goToSource, registerSourceDocuments, showInSchematic };
