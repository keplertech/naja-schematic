// The waveform demo's page: the viewer (../viewer.html) over the waveform
// viewer (surfer.html), linked both ways. The waveform cursor's time puts
// every captured net's value on the schematic (signal_values_response, by
// net); a wire clicked in the schematic shows its signal in the waveforms
// (net_selected). The format chosen for a value in the schematic
// (value_format_selected) is kept in this browser, per design.
import {readVcd} from './vcd.js';

const $ = (id) => document.getElementById(id);
const id = new URLSearchParams(location.search).get('design') || 'serv';
const design = NAJA_DEMO_DESIGNS[id];
const origin = location.origin;
const status = (text) => { $('status').textContent = text; };

let trace = null, time = 0;
let viewer = null;       // the viewer's Module, once its design is loaded
let wavesReady = false;

// The formats chosen for values, by signal: the viewer names the signals, the
// page saves them, and sends each with its signal's values.
const FORMATS_KEY = `naja-value-formats-${id}`;
const signalKey = (s) => JSON.stringify([s.path, s.net]);
let formats = {};
try { formats = JSON.parse(localStorage.getItem(FORMATS_KEY)) || {}; } catch (e) { /* none, or no storage */ }

function onFormatSelected(note) {
  for (const signal of note.signals) {
    if (note.format === 'hex') delete formats[signalKey(signal)];  // the default
    else formats[signalKey(signal)] = note.format;
  }
  try { localStorage.setItem(FORMATS_KEY, JSON.stringify(formats)); } catch (e) { /* private mode */ }
}

function showValues() {
  $('time').textContent = `${time} ${design.waves.unit}`;
  if (!viewer || !trace) return;
  viewer.deliverMessage(JSON.stringify({
    response: 'signal_values_response', time: String(time), unit: design.waves.unit,
    items: trace.itemsAt(time).map((item) => {
      const format = formats[signalKey(item)];
      return format ? {...item, format} : item;
    })
  }));
}

function onNetSelected(note) {
  if (!note.signal) {
    status(`${note.label || 'This net'} has no signal of its own in the simulation.`);
    return;
  }
  const signal = trace.signals.find((s) => s.net === note.signal.net &&
    s.path.length === note.signal.path.length && s.path.every((name, i) => name === note.signal.path[i]));
  if (!signal) return;
  status(`Selected ${signal.wave}`);
  if (wavesReady) toWaves('show-signal', {signal: signal.wave});
}

const toWaves = (kind, extra) =>
  $('waves').contentWindow.postMessage({channel: 'naja-waves', kind, ...extra}, origin);

// Called by the viewer page (demo.js) with its Module, before it starts.
window.najaViewerStarting = (module) => {
  module.najaOnNotification = (json) => {
    const note = JSON.parse(json);
    if (note.request === 'net_selected') onNetSelected(note);
    if (note.request === 'value_format_selected') onFormatSelected(note);
  };
  const chained = module.najaOnMessage;
  module.najaOnMessage = (json) => {
    if (chained) chained(json);
    // The values go with a root load: sent once it's done with.
    if (json.includes('"response":"root_response"')) setTimeout(() => { viewer = module; showValues(); }, 0);
  };
};

window.addEventListener('message', (event) => {
  if (event.source !== $('waves').contentWindow || event.origin !== origin ||
      event.data?.channel !== 'naja-waves') return;
  const message = event.data;
  if (message.kind === 'ready') {
    toWaves('open', {data: trace.text, signals: design.waves.signals, markers: design.waves.markers,
                     range: design.waves.range, time});
  } else if (message.kind === 'loaded') {
    wavesReady = true;
    status('Move the waveform cursor to see the values at that time; click a wire to find its waveform.');
  } else if (message.kind === 'cursor') {
    time = message.time;
    showValues();
  } else if (message.kind === 'error') {
    status(`Waveforms: ${message.message}`);
    console.error(`Waveforms: ${message.message}`);
  }
});

function setUpDivider() {
  const rows = (share) => {
    const waves = Math.min(75, Math.max(15, share));
    document.body.style.gridTemplateRows = `auto minmax(0, 1fr) 6px ${waves}%`;
    return waves;
  };
  let share = 29;
  $('divider').addEventListener('pointerdown', (down) => {
    $('divider').setPointerCapture(down.pointerId);
    document.body.classList.add('dragging');
  });
  $('divider').addEventListener('pointermove', (move) => {
    if (document.body.classList.contains('dragging'))
      share = rows(100 * (1 - move.clientY / window.innerHeight));
  });
  const stop = () => document.body.classList.remove('dragging');
  $('divider').addEventListener('pointerup', stop);
  $('divider').addEventListener('pointercancel', stop);
  $('divider').addEventListener('keydown', (key) => {
    if (key.key === 'ArrowUp') share = rows(share + 3);
    if (key.key === 'ArrowDown') share = rows(share - 3);
  });
}

async function start() {
  if (!design?.waves) throw new Error(`no waveforms for design "${id}"`);
  $('title').textContent = design.waves.title;
  setUpDivider();
  const response = await fetch('../' + design.dir + design.waves.vcd);
  if (!response.ok) throw new Error(`${design.waves.vcd}: HTTP ${response.status}`);
  const text = await new Response(response.body.pipeThrough(new DecompressionStream('gzip'))).text();
  trace = readVcd(text, design.waves.scope, design.top);
  trace.text = text;
  time = design.waves.time;
  $('schematic').src = '../viewer.html?design=' + encodeURIComponent(id);
  $('waves').src = 'surfer.html';
}
start().catch((error) => { status(String(error)); console.error(error); });
