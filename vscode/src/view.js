// One schematic: a webview panel running the viewer, and the Backend
// answering it.
"use strict";

const crypto = require("crypto");
const path = require("path");
const vscode = require("vscode");
const { Backend } = require("./backend");
const { goToSource } = require("./editor");
const { explainFailure } = require("./failure");
const { SourceRequests } = require("./sources");

const VIEW_TYPE = "najaSchematic.view";
const FOUND = /"response"\s*:\s*"find_source_response"/;
const TOP = /"response"\s*:\s*"top_view_response"/;
const LOG_TAIL = 200;  // log lines kept to say why loading failed
const LOG_SHOWN = 12;  // of them, those shown when naja gave no reason

/** {name, ports, instances} (names, a bus once; instances null if not sent) of a top_view_response. */
function topOf({ found, name, ports, contents, nets }) {
  if (!found) return null;
  const names = ports.map((port) =>
    port.bit === undefined ? port.name : port.name.slice(0, port.name.lastIndexOf("[")));
  const instances = contents
    ? [...new Set(nets.flatMap((net) => net.occurrences.map(({ path }) => path[0][0])))] : null;
  return { name, ports: [...new Set(names)], instances };
}

class SchematicView {
  /**
   * `design`: {title, folder, load()}, load() giving {args, cwd} from the
   * current settings (it may throw); `backend`: findBackend()'s answer.
   */
  constructor(context, log, design, backend) {
    this.log = log;
    this.design = design;
    this.python = backend;
    this.backend = null;
    this.run = 0;  // which page and process a message belongs to
    this.answered = false;
    this.finds = [];  // the find() calls waiting, in order
    this.disposed = false;
    this.top = null;  // the design's topOf(), once its top is drawn
    this.waveforms = null;  // the WaveformLink, if any
    this.media = vscode.Uri.joinPath(context.extensionUri, "media");
    this.panel = vscode.window.createWebviewPanel(
      VIEW_TYPE, design.title, vscode.ViewColumn.Beside, {
        enableScripts: true,
        // The viewer's state (what's drawn, opened, selected) is only in the page.
        retainContextWhenHidden: true,
        localResourceRoots: [this.media, vscode.Uri.file(path.dirname(backend.bundle))],
      });
    this.panel.iconPath = new vscode.ThemeIcon("circuit-board");
    this.panel.webview.onDidReceiveMessage((message) => this.receive(message));
    this.panel.onDidDispose(() => {
      this.disposed = true;
      this.link(null);
      this.backend?.stop();
      this.dropFinds();
    });
    this.load();
  }

  /** Loads the design from its files, in a new process and a new page. */
  load() {
    this.backend?.stop();
    this.dropFinds();
    const run = ++this.run;
    this.answered = false;
    this.ended = false;
    this.tail = [];
    this.status = { text: "Loading design..." };
    let args, cwd;
    try {
      ({ args, cwd } = this.design.load());
    } catch (error) {
      this.backend = null;
      this.status = { text: error.message, failed: true };
      this.panel.webview.html = this.html(run);
      return;
    }
    this.log.info(`${this.python.python} -m naja_schematic --stdio ${args.join(" ")}  (in ${cwd})`);
    const sources = new SourceRequests((json) => this.backend.send(json), (subject, locations) =>
      goToSource(this, subject, locations).catch((error) => this.log.error(String(error))));
    this.backend = new Backend(this.python.python, args, cwd, {
      message: (json) => {
        if (!this.answered) {
          this.answered = true;
          this.setStatus(null);
        }
        if (this.finds.length && FOUND.test(json)) {
          const reply = JSON.parse(json);
          this.finds.shift()(reply);
          // The viewer draws it; that there's nothing is said by VSCode.
          if (!reply.instances.length && !reply.nets.length) return;
        }
        // Sources open in VSCode's editor: the viewer has no Source tab here.
        if (sources.take(json)) return;
        if (TOP.test(json)) this.top = topOf(JSON.parse(json)) ?? this.top;
        this.toViewer(json);
        this.waveforms?.replied(json);
      },
      log: (line) => {
        this.log.info(line);
        this.tail = [...this.tail, line].slice(-LOG_TAIL);
        if (!this.answered) this.setStatus({ text: "Loading design...", detail: line });
      },
      exit: (how) => {
        this.log.error(`naja-schematic ended: ${how}`);
        this.ended = true;
        this.dropFinds();
        const why = this.answered ? null : explainFailure(this.tail, args);
        this.setStatus({
          text: this.answered ? `The netlist server ended (${how}).`
                              : `The design couldn't be loaded (${how}).`,
          detail: this.tail.slice(-LOG_SHOWN).join("\n"),
          ...why,
          failed: true,
        });
      },
    });
    this.panel.webview.html = this.html(run);
  }

  /** A message for the viewer, as if its netlist server had sent it. */
  toViewer(json) {
    this.panel.webview.postMessage({ type: "reply", run: this.run, json });
  }

  /** Links waveforms (a WaveformLink) in place of the ones linked; null: none. */
  link(waveforms) {
    this.waveforms?.dispose();
    this.waveforms = waveforms;
  }

  get loaded() { return this.answered && !this.ended && !this.disposed; }

  /**
   * Asks what lines of a source file became (find_source) and has the viewer
   * draw it; resolves to the reply, null if there won't be one.
   */
  find(request) {
    return new Promise((resolve) => {
      this.finds.push(resolve);
      this.backend.send(JSON.stringify({ request: "find_source", ...request }));
    });
  }

  dropFinds() {
    for (const resolve of this.finds.splice(0)) resolve(null);
  }

  /** Text over the viewer; null: none. Kept for a page that isn't up yet. */
  setStatus(status) {
    this.status = status;
    this.panel.webview.postMessage({ type: "status", run: this.run, status });
  }

  receive(message) {
    if (message.run !== this.run) return;  // from the page before a reload
    switch (message.type) {
      case "ready":
        this.setStatus(this.status);
        break;
      case "request":
        this.backend?.send(message.json);
        this.waveforms?.requested(message.json);
        break;
      case "error":
        this.log.error(`viewer: ${message.text}`);
        break;
      case "log":
        this.log.debug(`viewer: ${message.text}`);
        break;
      case "save":
        this.save(message.name, message.text);
        break;
      case "command":
        if (message.command === "reload") this.load();
        else if (message.command === "showLog") this.log.show();
        break;
    }
  }

  async save(name, text) {
    const uri = await vscode.window.showSaveDialog({
      defaultUri: vscode.Uri.file(path.join(this.design.folder, path.basename(name))),
    });
    if (!uri) return;
    try {
      await vscode.workspace.fs.writeFile(uri, Buffer.from(text, "utf8"));
    } catch (error) {
      vscode.window.showErrorMessage(`Couldn't write ${uri.fsPath}: ${error.message}`);
    }
  }

  html(run) {
    const webview = this.panel.webview;
    const nonce = crypto.randomBytes(16).toString("base64");
    const src = (uri) => webview.asWebviewUri(uri).toString().replaceAll("&", "&amp;");
    // 'unsafe-eval': Emscripten's C++ bindings (embind) build their wrappers
    // with new Function(). blob: is the viewer's SVG export (webview.js).
    const policy = [
      "default-src 'none'",
      `script-src 'nonce-${nonce}' 'unsafe-eval' 'wasm-unsafe-eval'`,
      `style-src 'nonce-${nonce}'`,
      "connect-src blob: data:",
    ].join("; ");
    return `<!doctype html>
<html lang="en">
  <head>
    <meta charset="utf-8">
    <meta http-equiv="Content-Security-Policy" content="${policy}">
    <style nonce="${nonce}">
      html, body { margin: 0; padding: 0; height: 100%; overflow: hidden; }
      /* !important stops SDL from pinning an inline pixel size on the canvas. */
      #canvas { position: absolute; inset: 0; width: 100% !important; height: 100% !important;
                border: 0; padding: 0; display: block; outline: none; }
      #status { position: absolute; inset: 0; display: flex; flex-direction: column; gap: 12px;
                align-items: center; justify-content: center;
                background: var(--vscode-editor-background); color: var(--vscode-foreground); }
      #status[hidden], #actions[hidden] { display: none; }
      #text { max-width: 90%; text-align: center; }
      #detail { margin: 0; max-width: 90%; max-height: 50%; overflow: auto; white-space: pre-wrap;
                color: var(--vscode-descriptionForeground);
                font-family: var(--vscode-editor-font-family); }
      button { border: 0; padding: 6px 12px; cursor: pointer;
               color: var(--vscode-button-foreground); background: var(--vscode-button-background); }
      button:hover { background: var(--vscode-button-hoverBackground); }
    </style>
  </head>
  <body data-run="${run}" data-vscode-context='{"preventDefaultContextMenuItems": true}'>
    <canvas id="canvas" tabindex="-1"></canvas>
    <div id="status">
      <div id="text">Loading viewer...</div>
      <pre id="detail"></pre>
      <div id="actions" hidden>
        <button data-command="reload">Try Again</button>
        <button data-command="showLog">Show Log</button>
      </div>
    </div>
    <script nonce="${nonce}" src="${src(vscode.Uri.file(this.python.bundle))}"></script>
    <script nonce="${nonce}" src="${src(vscode.Uri.joinPath(this.media, "webview.js"))}"></script>
  </body>
</html>`;
  }
}

module.exports = { SchematicView, VIEW_TYPE };
