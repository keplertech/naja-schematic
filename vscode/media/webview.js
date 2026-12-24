// The page around the viewer (the naja_schematic package's WASM bundle, see
// view.js): its requests go to the extension, which relays them to the
// netlist server, and the replies come back the same way.
"use strict";

(() => {
  const vscode = acquireVsCodeApi();
  const run = Number(document.body.dataset.run);
  const post = (message) => vscode.postMessage({ run, ...message });
  const canvas = document.getElementById("canvas");
  const element = (id) => document.getElementById(id);

  let app = null;
  const pending = [];

  function showStatus(status) {
    element("status").hidden = !status;
    if (!status) return;
    element("text").textContent = status.text;
    element("detail").textContent = status.detail ?? "";
    element("actions").hidden = !status.failed;
  }

  window.addEventListener("message", ({ data }) => {
    if (data.run !== run) return;
    if (data.type === "status") showStatus(data.status);
    else if (data.type === "reply" && app) app.deliverMessage(data.json);
    else if (data.type === "reply") pending.push(data.json);
  });

  for (const button of document.querySelectorAll("button"))
    button.addEventListener("click", () => post({ type: "command", command: button.dataset.command }));

  canvas.addEventListener("contextmenu", (event) => event.preventDefault());
  canvas.addEventListener("mousedown", () => canvas.focus());

  // VSCode runs its own keybindings for keys pressed in a webview too: keep
  // the chords the viewer uses (AppLogic.cpp, handleShortcuts(), and its
  // text fields) to it, and let every other one through. They're
  // Ctrl on macOS too, in a browser build: Cmd is all VSCode's.
  const viewerChords = new Set(["f", "g", "k", "c", "a", "0", "=", "+", "-"]);
  canvas.addEventListener("keydown", (event) => {
    if (event.ctrlKey && !event.metaKey && !event.altKey &&
        viewerChords.has(event.key.toLowerCase()) &&
        (!event.shiftKey || ["=", "+"].includes(event.key)))
      event.stopPropagation();
  });

  // The viewer saves a file (File > Export Schematic as SVG...) as a
  // browser download: ask the extension for a save dialog instead.
  document.addEventListener("click", async (event) => {
    const link = event.target.closest?.("a[download]");
    if (!link?.href.startsWith("blob:")) return;
    event.preventDefault();
    event.stopPropagation();
    try {
      post({ type: "save", name: link.download, text: await (await fetch(link.href)).text() });
    } catch (error) {
      post({ type: "error", text: `Export failed: ${error}` });
    }
  }, true);

  function failed(error) {
    post({ type: "error", text: String(error) });
    showStatus({ text: "The viewer couldn't start.", detail: String(error), failed: true });
  }

  post({ type: "ready" });
  if (typeof createNajaSchematic !== "function") {
    failed("The viewer bundle couldn't be read.");
    return;
  }
  createNajaSchematic({
    canvas,
    najaEmbedded: true,
    najaHostEditor: true,  // no Source tab: sources open in VSCode (sources.js)
    najaSend: (json) => post({ type: "request", json }),
    print: (text) => post({ type: "log", text }),
    printErr: (text) => post({ type: "error", text }),
  }).then((module) => {
    app = module;
    for (const json of pending.splice(0)) app.deliverMessage(json);
    canvas.focus();
  }).catch(failed);
})();
