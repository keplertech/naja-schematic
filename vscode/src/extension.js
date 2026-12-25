"use strict";

const { execFile } = require("child_process");
const path = require("path");
const { promisify } = require("util");
const vscode = require("vscode");
const { findBackend } = require("./backend");
const { designArguments, resolvePath } = require("./design");
const { registerSourceDocuments, showInSchematic } = require("./editor");
const { SchematicView } = require("./view");

const SETTINGS = ["files", "top", "liberty", "defines", "verilog", "allowUnknownDesigns",
                  "yosysSrc", "sourceRoots", "workingDirectory", "extraArgs", "pythonPath"];

let context, log;
const views = new Set();  // the one last used at the end

function settingsFor(uri) {
  const configuration = vscode.workspace.getConfiguration("najaSchematic", uri);
  return Object.fromEntries(SETTINGS.map((name) => [name, configuration.get(name)]));
}

const ownPython = () => process.platform === "win32"
  ? path.join(context.globalStorageUri.fsPath, "venv", "Scripts", "python.exe")
  : path.join(context.globalStorageUri.fsPath, "venv", "bin", "python");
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
  const found = await findBackend([await selectedPython(uri), ...systemPythons(), ownPython()]);
  if (found) return found;
  const choice = await vscode.window.showErrorMessage(
    "Schematics need the naja-schematic Python package, which wasn't found. Install it from " +
    "PyPI in an environment of this extension's own, or choose an interpreter that has it.",
    "Install", "Open Settings");
  if (choice === "Install") return install();
  if (choice) vscode.commands.executeCommand("workbench.action.openSettings", "najaSchematic.pythonPath");
  return null;
}

/** Installs the package from PyPI in a virtual environment in the extension's storage. */
function install() {
  return vscode.window.withProgress({
    location: vscode.ProgressLocation.Notification,
    title: "Installing naja-schematic...",
  }, async () => {
    const run = async (command, args) => {
      log.info([command, ...args].join(" "));
      const { stdout, stderr } = await promisify(execFile)(command, args, { maxBuffer: 1 << 26 });
      if (stdout.trim()) log.info(stdout.trim());
      if (stderr.trim()) log.info(stderr.trim());
    };
    try {
      await vscode.workspace.fs.createDirectory(context.globalStorageUri);
      const venv = path.join(context.globalStorageUri.fsPath, "venv");
      let error = null;
      for (const python of systemPythons()) {
        try {
          await run(python, ["-m", "venv", venv]);
          error = null;
          break;
        } catch (e) {
          error = e;
        }
      }
      if (error) throw error;
      await run(ownPython(), ["-m", "pip", "install", "--upgrade", "naja-schematic"]);
      const found = await findBackend([ownPython()]);
      if (!found) throw new Error("the installed package has no viewer");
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
    vscode.commands.registerCommand("najaSchematic.showLog", () => log.show()),
  );
  return { views };  // for test/integration
}

function deactivate() {
  for (const view of views) view.backend?.stop();
}

module.exports = { activate, deactivate };
