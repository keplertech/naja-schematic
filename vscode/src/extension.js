"use strict";

const path = require("path");
const vscode = require("vscode");
const { findBackend } = require("./backend");
const { designArguments, resolvePath } = require("./design");
const { registerSourceDocuments, showInSchematic } = require("./editor");
const { installPackage, updatePackage, venvPython } = require("./package");
const { SchematicView } = require("./view");
const { linkWaveforms } = require("./waveforms");

const SETTINGS = ["files", "top", "liberty", "defines", "generics", "verilog",
                  "allowUnknownDesigns", "yosysSrc", "sourceRoots", "workingDirectory", "extraArgs", "pythonPath"];

let context, log;
const views = new Set();  // the one last used at the end

function settingsFor(uri) {
  const configuration = vscode.workspace.getConfiguration("najaSchematic", uri);
  return Object.fromEntries(SETTINGS.map((name) => [name, configuration.get(name)]));
}

const UPDATE_INTERVAL = 60 * 60 * 1000;  // ms between two looks for a new release

const ownVenv = () => path.join(context.globalStorageUri.fsPath, "venv");
const systemPythons = () => process.platform === "win32" ? ["python", "py"] : ["python3", "python"];

/** The interpreter selected in the Python extension, if that's installed. */
async function selectedPython(uri) {
  const extension = vscode.extensions.getExtension("ms-python.python");
  if (!extension) return null;
  try {
    const { environments } = await extension.activate() ?? extension.exports;
    const environment = await environments.resolveEnvironment(
      environments.getActiveEnvironmentPath(uri));
    return environment?.executable.uri?.fsPath ?? null;
  } catch (error) {
    log.warn(`The Python extension gave no interpreter: ${error.message}`);
    return null;
  }
}

async function backendFor(uri, settings, folder) {
  if (settings.pythonPath) {
    // As given when it's a command to find on PATH.
    const python = /[\\/]/.test(settings.pythonPath)
      ? resolvePath(settings.pythonPath, folder) : settings.pythonPath;
    const found = await findBackend([python]);
    if (found) return found;
    const choice = await vscode.window.showErrorMessage(
      `${python} (najaSchematic.pythonPath) doesn't run, or has no naja-schematic package ` +
      "with its viewer.", "Open Settings");
    if (choice) vscode.commands.executeCommand("workbench.action.openSettings", "najaSchematic.pythonPath");
    return null;
  }
  // Else always the extension's own environment, at the latest release: any
  // other may hold an older one, and isn't ours to upgrade.
  preparing ??= ownBackend(uri).finally(() => { preparing = null; });
  return preparing;
}

let preparing = null;  // ownBackend() running: pip mustn't run twice at once
let updated = -Infinity;

async function ownBackend(uri) {
  const python = venvPython(ownVenv());
  const installed = await findBackend([python]);
  if (installed) {
    // Not under an open schematic, whose process runs from these files.
    if (views.size || Date.now() - updated < UPDATE_INTERVAL) return installed;
    await update();
    const found = await findBackend([python]);
    if (found) return found;
  }
  const choice = await vscode.window.showErrorMessage(
    "Schematics need the naja-schematic Python package. Install it from PyPI in an " +
    "environment of this extension's own, kept at the latest release?",
    "Install", "Open Settings");
  if (choice === "Install") return install(uri);
  if (choice) vscode.commands.executeCommand("workbench.action.openSettings", "najaSchematic.pythonPath");
  return null;
}

/** Brings the package up to date; the installed one is still used when that fails. */
function update() {
  return vscode.window.withProgress({
    location: vscode.ProgressLocation.Notification,
    title: "Checking for a new naja-schematic...",
  }, async () => {
    try {
      await updatePackage(ownVenv(), (text) => log.info(text));
      updated = Date.now();
    } catch (error) {
      log.warn(`naja-schematic wasn't updated: ${error.stderr || error.message}`);
    }
  });
}

/** Installs the package from PyPI in a virtual environment in the extension's storage. */
function install(uri) {
  return vscode.window.withProgress({
    location: vscode.ProgressLocation.Notification,
    title: "Installing naja-schematic...",
  }, async () => {
    try {
      await vscode.workspace.fs.createDirectory(context.globalStorageUri);
      await installPackage(ownVenv(), [await selectedPython(uri), ...systemPythons()],
                           (text) => log.info(text));
      const found = await findBackend([venvPython(ownVenv())]);
      if (!found) throw new Error("the installed package has no viewer");
      updated = Date.now();
      return found;
    } catch (error) {
      log.error(String(error.stderr || error.message));
      showError("Installing naja-schematic failed.");
      return null;
    }
  });
}

async function showError(message) {
  if (await vscode.window.showErrorMessage(message, "Show Log")) log.show();
}

async function openFiles(uris) {
  const folder = vscode.workspace.getWorkspaceFolder(uris[0])?.uri.fsPath ??
    path.dirname(uris[0].fsPath);
  const settings = settingsFor(uris[0]);
  const files = uris.map((uri) => uri.fsPath);
  // From the settings as they are at each (re)load.
  const load = () => {
    const current = settingsFor(uris[0]);
    return {
      args: designArguments(files, current, folder),
      cwd: current.workingDirectory ? resolvePath(current.workingDirectory, folder) : folder,
    };
  };
  try {
    load();
  } catch (error) {
    vscode.window.showErrorMessage(error.message);
    return;
  }
  const backend = await backendFor(uris[0], settings, folder);
  if (!backend) return;
  log.info(`naja-schematic ${backend.version} in ${backend.python}`);
  const view = new SchematicView(context, log, {
    title: `Schematic: ${path.basename(files[0])}${files.length > 1 ? ` +${files.length - 1}` : ""}`,
    folder,
    load,
  }, backend);
  views.add(view);
  // For the editor's entries, only shown when there's a schematic.
  const update = () =>
    vscode.commands.executeCommand("setContext", "najaSchematic.opened", views.size > 0);
  update();
  view.panel.onDidDispose(() => {
    views.delete(view);
    update();
  });
  view.panel.onDidChangeViewState(() => {
    if (!view.panel.active) return;
    views.delete(view);
    views.add(view);
  });
}

/** From the Explorer (the clicked file, then the selection), an editor's title or the palette. */
async function open(uri, selection) {
  const uris = Array.isArray(selection) && selection.length ? selection
    : [uri ?? vscode.window.activeTextEditor?.document.uri].filter(Boolean);
  if (!uris.length) {
    vscode.window.showErrorMessage("Open or select a Verilog, SystemVerilog or VHDL file first.");
    return;
  }
  const notFile = uris.find((u) => u.scheme !== "file");
  if (notFile) {
    vscode.window.showErrorMessage(`Save the file first: ${notFile.path}`);
    return;
  }
  await openFiles(uris);
}

async function openDesign() {
  const folders = vscode.workspace.workspaceFolders ?? [];
  const configured = folders.filter((folder) => settingsFor(folder.uri).files?.length);
  if (!configured.length) {
    const choice = await vscode.window.showErrorMessage(
      "Name the design's files in the najaSchematic.files setting first.", "Open Settings");
    if (choice) vscode.commands.executeCommand("workbench.action.openWorkspaceSettings", "najaSchematic.files");
    return;
  }
  let folder = configured[0];
  if (configured.length > 1) {
    const picked = await vscode.window.showQuickPick(
      configured.map((f) => ({ label: f.name, folder: f })), { placeHolder: "Design to open" });
    if (!picked) return;
    folder = picked.folder;
  }
  await openFiles(settingsFor(folder.uri).files.map(
    (file) => vscode.Uri.file(resolvePath(file, folder.uri.fsPath))));
}

/** Links the schematic last used to a trace: the clicked file, else asked for. */
async function link(uri) {
  const view = [...views].findLast((v) => v.loaded);
  if (!view) {
    vscode.window.showErrorMessage("Open the schematic of the design simulated first.");
    return;
  }
  try {
    await linkWaveforms(view, uri, context.workspaceState, log);
  } catch (error) {
    log.error(error.stack);
    showError(`The waveforms couldn't be linked: ${error.message}`);
  }
}

function activate(extensionContext) {
  context = extensionContext;
  log = vscode.window.createOutputChannel("Naja Schematic", { log: true });
  context.subscriptions.push(
    log,
    registerSourceDocuments(),
    vscode.commands.registerCommand("najaSchematic.open", open),
    vscode.commands.registerCommand("najaSchematic.openDesign", openDesign),
    vscode.commands.registerCommand("najaSchematic.reload", () => {
      for (const view of views) if (view.panel.active) view.load();
    }),
    vscode.commands.registerCommand("najaSchematic.show", () =>
      showInSchematic([...views].reverse(), false)),
    vscode.commands.registerCommand("najaSchematic.add", () =>
      showInSchematic([...views].reverse(), true)),
    vscode.commands.registerCommand("najaSchematic.linkWaveforms", link),
    vscode.commands.registerCommand("najaSchematic.showLog", () => log.show()),
  );
  return { views };  // for test/integration
}

function deactivate() {
  for (const view of views) view.backend?.stop();
}

module.exports = { activate, deactivate };
