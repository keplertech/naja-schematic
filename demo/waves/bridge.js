// Runs Surfer (surfer/, unmodified) in this frame for waves.js: its control
// protocol (WCP) loads the trace, adds signals and sets the cursor. The
// protocol doesn't report the cursor, so it's read from Surfer's state.
import init, {start_wcp, next_wcp_sc_message, handle_wcp_cs_message, inject_message, get_state}
  from './surfer/surfer.js';

const origin = location.origin;
const tell = (kind, extra) => parent.postMessage({channel: 'naja-waves', kind, ...extra}, origin);
const fail = (reason) => tell('error', {message: String(reason?.message ?? reason)});
window.on_surfer_error = fail;
window.surfer_notify_host = () => {};

// The trace is only served compressed, and Surfer loads http(s) URLs: it's
// given one of this page's, answered here with the trace's text.
const TRACE_URL = new URL('trace.vcd', location.href).href;
let traceText = null;
const realFetch = window.fetch.bind(window);
window.fetch = async (request, options) => {
  if ((request.url ?? String(request)) !== TRACE_URL) return realFetch(request, options);
  const response = new Response(traceText);
  // Surfer reads it, and a response made here has none.
  Object.defineProperty(response, 'url', {value: TRACE_URL});
  return response;
};

// One command at a time: replies carry no id.
let active = null, config = null, loaded = false;
const queue = [];
function command(name, args = {}) {
  return new Promise((resolve, reject) => { queue.push({name, args, resolve, reject}); next(); });
}
function next() {
  if (active || !queue.length) return;
  active = queue.shift();
  handle_wcp_cs_message(JSON.stringify({type: 'command', command: active.name, ...active.args}))
    .catch((reason) => { const failed = active; active = null; failed.reject(reason); next(); });
}
async function readReplies() {
  for (;;) {
    const raw = await next_wcp_sc_message();
    if (raw === undefined) return;
    const message = JSON.parse(raw);
    if (message.type === 'greeting') tell('ready');
    else if (message.type === 'event') { if (message.event === 'waveforms_loaded') setUp().catch(fail); }
    else if (active) {
      const done = active;
      active = null;
      if (message.type === 'error') done.reject(new Error(message.message || message.error));
      else done.resolve(message);
      next();
    }
  }
}

const rows = new Map();  // signal -> its displayed item's id
async function addSignal(signal) {
  // One by one: a signal Surfer doesn't know is skipped with no error.
  const reply = await command('add_variables', {variables: [signal]});
  if (reply.ids?.length !== 1) throw new Error(`no signal ${signal}`);
  rows.set(signal, reply.ids[0]);
}
async function showSignal(signal) {
  let {ids} = await command('get_item_list');
  if (!ids.includes(rows.get(signal))) {
    await addSignal(signal);
    ({ids} = await command('get_item_list'));
  }
  await command('focus_item', {id: rows.get(signal)});
  await get_state();
  inject_message(JSON.stringify({ScrollToItem: ids.indexOf(rows.get(signal))}));
  await get_state();
  tell('shown', {signal});
}

let cursor = null, asked = null;
async function setUp() {
  if (loaded) return;
  // The schematic is the way around the design here: the waves alone.
  for (const part of ['SidePanel', 'Menu', 'Toolbar', 'Overview', 'Statusbar'])
    inject_message(JSON.stringify({[`Set${part}Visible`]: false}));
  for (const signal of config.signals) await addSignal(signal);
  await command('add_markers', {markers: config.markers.map((m) => ({...m, move_focus: false}))});
  await command('set_viewport_range', {start: config.range[0], end: config.range[1]});
  asked = {time: config.time, until: Date.now() + 2000};
  cursor = config.time;
  await command('set_cursor', {timestamp: config.time});
  loaded = true;
  tell('loaded');
}

// Surfer's state is RON; its cursor a big integer: (sign, [32-bit words]).
function cursorOf(state) {
  const match = /\bcursor:\s*Some\(\s*\(\s*(-?1|0)\s*,\s*\[([\d,\s]*)\]/.exec(state ?? '');
  if (!match) return null;
  let value = 0n;
  for (const word of match[2].split(',').map((s) => s.trim()).filter(Boolean).reverse())
    value = (value << 32n) + BigInt(word);
  return match[1] === '-1' ? 0 : Number(value);
}
async function watchCursor() {
  if (loaded && !document.hidden) {
    const now = cursorOf(await get_state());
    // Ours takes a frame or two to be there.
    if (asked && now !== asked.time && Date.now() < asked.until) return;
    asked = null;
    if (now !== null && now !== cursor) { cursor = now; tell('cursor', {time: now}); }
  }
}

window.addEventListener('message', (event) => {
  if (event.source !== parent || event.origin !== origin || event.data?.channel !== 'naja-waves') return;
  const message = event.data;
  if (message.kind === 'open' && !config) {
    config = message;
    traceText = message.data;
    command('load', {source: TRACE_URL}).catch(fail);
  } else if (message.kind === 'show-signal' && loaded) showSignal(message.signal).catch(fail);
});

try {
  await init({module_or_path: './surfer/surfer_bg.wasm'});
  await start_wcp();
  readReplies().catch(fail);
  await handle_wcp_cs_message(JSON.stringify({type: 'greeting', version: '0', commands: ['waveforms_loaded']}));
  await get_state();
  (async () => { for (;;) { try { await watchCursor(); } catch (reason) { fail(reason); } await new Promise((r) => setTimeout(r, 100)); } })();
} catch (reason) { fail(reason); }
