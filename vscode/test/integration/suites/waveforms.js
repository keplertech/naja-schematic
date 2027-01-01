// A schematic linked to a trace in VaporView, both ways.
"use strict";

const assert = require("node:assert/strict");
const path = require("path");
const vscode = require("vscode");
const { drawing, opened, record, until } = require("../helpers");

module.exports = async () => {
  const view = await opened("najaSchematic.openDesign");
  const page = record(view);
  await drawing(view, page);

  const values = [];
  const toViewer = view.toViewer.bind(view);
  view.toViewer = (json) => {
    if (json.includes("signal_values_response")) values.push(JSON.parse(json));
    toViewer(json);
  };
  const at = (time) => until(`the values at ${time}`, () => values.findLast((v) => v.time === String(time)));
  const value = ({ items }, levels, net) =>
    items.find((i) => i.net === net && i.path.join() === levels.join())?.value;

  const trace = vscode.Uri.file(
    path.join(vscode.workspace.workspaceFolders[0].uri.fsPath, "counter.vcd"));
  await vscode.commands.executeCommand("najaSchematic.linkWaveforms", trace);
  // The design's scope is found by its ports: tb has only two of them.
  const first = await at(0);
  assert.equal(value(first, [], "count"), "XXXX");
  assert.equal(value(first, [], "rst"), "1");
  const schematicColumn = view.panel.viewColumn;
  const { orientation, groups } = await vscode.commands.executeCommand("vscode.getEditorLayout");
  assert.equal(orientation, 1);
  assert.equal(groups.length, 2);
  assert(groups[0].size > 1.5 * groups[1].size, JSON.stringify(groups));

  const waveforms = await vscode.extensions.getExtension("lramseyer.vaporview").activate();
  waveforms.setMarker({ uri: trace.toString(), time: 47 });
  const later = await at(47);
  assert.equal(later.unit, "ns");
  assert.equal(value(later, [], "count"), "0011");
  assert.equal(value(later, ["u_count"], "count"), "0011");
  assert.equal(value(later, [], "waves_top_gen_out_held"), "0010");
  assert.equal(value(later, [], "odd"), "0");
  // And exactly at a change, the value after it.
  waveforms.setMarker({ uri: trace.toString(), time: 55 });
  assert.equal(value(await at(55), [], "count"), "0100");
  const svg = await drawing(view, record(view));
  assert.match(svg, /0x4/);

  // A wire selected in the schematic shows its signal, in the waveforms' place.
  const added = [];
  const subscription = waveforms.onDidAddVariable((event) => added.push(...event.instancePath));
  view.receive({ type: "request", run: view.run, json: JSON.stringify({
    request: "net_selected", label: "count[3:0]", path: ["u_count"], id_path: [0], net_id: 2,
    signal: { path: ["u_count"], net: "count" } }) });
  await until("the signal", () => added.includes("tb.dut.u_count.count"));
  subscription.dispose();
  assert.equal(view.panel.viewColumn, schematicColumn);

  // A reload puts the values back; closing the trace takes them away.
  values.length = 0;
  view.load();
  assert.equal(value(await at(55), [], "count"), "0100");
  const tab = vscode.window.tabGroups.all.flatMap((group) => group.tabs)
    .find((t) => t.input?.uri?.toString() === trace.toString());
  await vscode.window.tabGroups.close(tab);
  await until("the values gone", () => values.at(-1).items.length === 0);
  assert.equal(view.waveforms, null);
  assert.deepEqual(page.errors(), []);
};
