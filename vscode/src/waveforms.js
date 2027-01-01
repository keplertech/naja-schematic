// A schematic linked to a trace open in VaporView (an extension of its own,
// used through its public API only): the marker's time puts the captured
// values on the schematic, and a wire selected there shows its signal in the
// waveforms.
"use strict";

const path = require("path");
const vscode = require("vscode");
const { designScopes, designSignals, parseHeader, readHeader } = require("./vcd");

const WAVEFORM_VIEWER = "lramseyer.vaporview";
const SELECTED = /"request"\s*:\s*"(net_selected|value_format_selected)"/;
const ROOT = /"response"\s*:\s*"root_response"/;
const FORMATS = "valueFormats";  // workspace state: signal -> format

const SCHEMATIC_OVER_WAVEFORMS = { orientation: 1, groups: [{ size: 0.68 }, { size: 0.32 }] };

const signalKey = ({ path: levels, net }) => JSON.stringify([levels, net]);

/**
 * The value now from getValuesAtTime()'s: a list, or its text, of the value
 * before and the one now (only the latter when nothing changes at that time).
 */
function currentValue(value, width) {
  const values = Array.isArray(value) ? value : [...String(value).matchAll(/"([^"]*)"/g)].map((m) => m[1]);
  const bits = values.at(-1)?.toUpperCase();
  if (!bits || !/^[01XZ]+$/.test(bits)) return null;
  return bits.padStart(width, /[XZ]/.test(bits[0]) ? bits[0] : "0");
}

class WaveformLink {
  constructor({ api, view, uri, signals, timescale, memento, log }) {
    Object.assign(this, { api, view, uri, signals, timescale, memento, log });
    this.time = 0;
    this.formats = memento.get(FORMATS, {});
    this.byNet = new Map(signals.map((signal) => [signalKey(signal), signal]));
    // Asked for once, under one of its names.
    this.waves = new Map();
    for (const { code, wave } of signals) if (!this.waves.has(code)) this.waves.set(code, wave);
    this.subscriptions = [
      api.onDidSetMarker((event) => {
        if (event.uri === uri.toString()) this.setTime(event.time);
      }),
      vscode.window.tabGroups.onDidChangeTabs(({ closed }) => {
        if (closed.some((tab) => tab.input?.uri?.toString() === uri.toString())) view.link(null);
      }),
    ];
  }

  async start() {
    const state = await this.api.getViewerState({ uri: this.uri.toString() });
    await this.setTime(state?.markerTime ?? 0);
  }

  setTime(time) {
    this.time = time;
    return this.update();
  }

  /** Sends the values at the marker; called meanwhile, again with the last time. */
  update() {
    this.again = true;
    this.updating ??= this.sendValues().catch((error) => this.log.error(`Waveforms: ${error.stack}`))
      .finally(() => { this.updating = null; });
    return this.updating;
  }

  async sendValues() {
    while (this.again && !this.disposed) {
      this.again = false;
      const { time } = this, start = Date.now();
      const found = new Map((await this.api.getValuesAtTime({
        uri: this.uri.toString(), time, instancePaths: [...this.waves.values()],
      })).map(({ instancePath, value }) => [instancePath, value]));
      if (this.disposed) return;
      this.log.debug(`Waveforms: ${found.size} values at ${time} in ${Date.now() - start} ms`);
      this.send(time, this.signals.map((signal) => {
        const item = { path: signal.path, net: signal.net,
                       value: currentValue(found.get(this.waves.get(signal.code)) ?? [], signal.width) };
        if (signal.msb !== null) Object.assign(item, { msb: signal.msb, lsb: signal.lsb });
        const format = this.formats[signalKey(signal)];
        return format ? { ...item, format } : item;
      }));
    }
  }

  send(time, items) {
    const { magnitude, unit } = this.timescale;
    this.view.toViewer(JSON.stringify({
      response: "signal_values_response", time: String(time * magnitude), unit, items,
    }));
  }

  /** A reply on its way to the viewer: a root load drops the values. */
  replied(json) {
    if (ROOT.test(json)) this.update();
  }

  /** A message from the viewer. */
  requested(json) {
    if (!SELECTED.test(json)) return;
    const note = JSON.parse(json);
    if (note.request === "value_format_selected") {
      for (const signal of note.signals) this.formats[signalKey(signal)] = note.format;
      this.memento.update(FORMATS, this.formats);
    } else if (note.signal) {
      const signal = this.byNet.get(signalKey(note.signal));
      if (signal) this.show(signal);
    }
  }

  async show(signal) {
    try {
      await this.api.addVariable({ uri: this.uri.toString(), instancePath: signal.wave, reveal: true });
    } catch (error) {
      this.log.error(`Waveforms: ${signal.wave}: ${error.message}`);
    }
  }

  dispose() {
    if (this.disposed) return;
    this.disposed = true;
    for (const subscription of this.subscriptions) subscription.dispose();
    if (!this.view.disposed) this.send(0, []);
  }
}

async function waveformViewer() {
  const extension = vscode.extensions.getExtension(WAVEFORM_VIEWER);
  if (extension) return await extension.activate() ?? extension.exports;
  const choice = await vscode.window.showErrorMessage(
    "Linking waveforms to a schematic needs the VaporView extension.", "Show Extension");
  if (choice) vscode.commands.executeCommand("extension.open", WAVEFORM_VIEWER);
  return null;
}

const openTraces = () => vscode.window.tabGroups.all.flatMap((group) => group.tabs)
  .map((tab) => tab.input)
  .filter((input) => input instanceof vscode.TabInputCustom && input.viewType.startsWith("vaporview."))
  .map((input) => input.uri);

async function pickTrace() {
  const open = openTraces();
  if (open.length === 1) return open[0];
  if (open.length) {
    return (await vscode.window.showQuickPick(
      open.map((uri) => ({ label: path.basename(uri.fsPath), description: uri.fsPath, uri })),
      { placeHolder: "Waveforms to link" }))?.uri;
  }
  return (await vscode.window.showOpenDialog({
    title: "Waveforms of the Schematic's Design", filters: { VCD: ["vcd"] } }))?.[0];
}

/** Where the design is in the trace: the scope like its top, asked for unless there's one. */
async function pickScope(header, top) {
  const matching = designScopes(header, top);
  if (matching.length === 1) return matching[0];
  const scopes = matching.length ? matching : header.scopes;
  return (await vscode.window.showQuickPick(
    scopes.map((scope) => ({ label: scope.map(({ name }) => name).join("."), scope })),
    { placeHolder: `Scope of ${top.name} in the trace` }))?.scope;
}

/** Links `view` to the trace `uri` (asked for when absent), opening it if it isn't. */
async function linkWaveforms(view, uri, memento, log) {
  const api = await waveformViewer();
  if (!api) return;
  uri ??= await pickTrace();
  if (!uri) return;
  if (!/\.vcd$/i.test(uri.path)) throw new Error("Only VCD files can be linked to a schematic for now.");
  if (!view.top) throw new Error("The schematic's design isn't loaded yet.");
  const header = parseHeader(await readHeader(uri.fsPath));
  const scope = await pickScope(header, view.top);
  if (!scope) return;
  const signals = designSignals(header, scope, view.top.name);
  if (!openTraces().some((open) => open.toString() === uri.toString())) {
    view.panel.reveal();
    const alone = vscode.window.tabGroups.all.length === 1;
    await vscode.commands.executeCommand("workbench.action.newGroupBelow");
    // A schematic needs the height more than a few signals do.
    if (alone) await vscode.commands.executeCommand("vscode.setEditorLayout", SCHEMATIC_OVER_WAVEFORMS);
    await api.openFile({ uri });
  }
  const link = new WaveformLink({ api, view, uri, signals, timescale: header.timescale, memento, log });
  view.link(link);
  log.info(`Linked ${signals.length} signals of ${uri.fsPath}, ` +
           `${scope.map(({ name }) => name).join(".")} being ${view.top.name}`);
  await link.start();
}

module.exports = { currentValue, linkWaveforms };
